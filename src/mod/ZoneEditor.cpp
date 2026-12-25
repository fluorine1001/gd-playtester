#include "ZoneEditor.hpp"
#include "Panel.hpp"
#include "Session.hpp"
#include "StartPanel.hpp"
#include "ZoneStore.hpp"
#include <algorithm>
#include <cmath>
#include <tuple>

using namespace geode::prelude;
using gdp::Kind;
using gdp::Point;
using gdp::Tool;
using gdp::Zone;

namespace {
constexpr float kTopBar = 28, kBottomBar = 74, kColumn = 300;
constexpr float kTools = 142, kToolRow = 31, kSwitches = 84, kList = 104, kListRow = 17;
constexpr int kListRows = 9;
constexpr float kSlide = 210; // the length of the slider, in the middle above as in the game's editor

float slideLeft() { return (CCDirector::get()->getWinSize().width - kSlide) / 2; }

CCPoint cc(Point p) { return {p.x, p.y}; }

// The colours the game uses to show hitboxes.
ccColor4F boxColor(Kind kind) {
    switch (kind) {
        case Kind::Hazard: case Kind::AnimatedHazard: return {1, .2f, .2f, .9f};
        case Kind::Solid: case Kind::Breakable: case Kind::Slope: return {.25f, .55f, 1, .9f};
        default: return {.2f, 1, .35f, .9f};
    }
}
} // namespace

void ZoneEditor::open(Closed closed) {
    auto editor = new ZoneEditor();
    if (!editor->init(std::move(closed))) { delete editor; return; }
    editor->autorelease();
    editor->setID("zone-editor"_spr);
    editor->m_noElasticity = true;
    editor->show();
}

bool ZoneEditor::init(Closed closed) {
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
    m_edit.grid = s_grid; m_edit.snapToObjects = s_snapToObjects; m_edit.brush = s_brush;
    m_edit.choose(s_tool);
    m_edit.part = m_partBefore = Session::get().part();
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
    refresh();
    moveView(m_view);
    schedule(schedule_selector(ZoneEditor::loadColumns));
    return true;
}

void ZoneEditor::onClose(CCObject* sender) {
    if (m_edit.busy()) m_edit.cancel();
    m_edit.finishPen();
    s_tool = m_edit.tool(); s_brush = m_edit.brush;
    const bool part = m_edit.part != m_partBefore;
    if (auto layer = PlayLayer::get()) {
        saveZones(layer->m_level, m_edit.zones);
        if (part) Session::get().setPart(layer, m_edit.part);
    }
    unschedule(schedule_selector(ZoneEditor::loadColumns));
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

void ZoneEditor::loadColumns(float) {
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
    return {size.width / 2, (kBottomBar + size.height - kTopBar) / 2};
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
    if (m_thumb) m_thumb->setPositionX(slideLeft() + (m_view.x - m_left) / (m_right - m_left) * kSlide);
}

void ZoneEditor::slideTo(float x) {
    moveView({m_left + std::clamp((x - slideLeft()) / kSlide, 0.f, 1.f) * (m_right - m_left), m_view.y});
}

#if GEODE_COMP_GD_VERSION >= 22090
bool ZoneEditor::scrollWheel(float y, float x) {
#else
void ZoneEditor::scrollWheel(float y, float x) {
#endif
    // As in the game's editor: up and down, sideways with Shift, zoom with Ctrl.
    const auto held = keys();
    if (held.ctrl) zoomTo(m_zoom * std::pow(1.1f, -std::clamp(y / 12, -3.f, 3.f)), getMousePos());
    else if (held.shift) moveView({m_view.x + (y + x) * 2 / m_zoom, m_view.y});
    else moveView({m_view.x + x * 2 / m_zoom, m_view.y - y * 2 / m_zoom});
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
    const auto size = CCDirector::get()->getWinSize();
    if (at.y < kBottomBar) return true;
    if (at.y > size.height - kTopBar) return at.x < 90 || at.x > size.width - 62 || std::abs(at.x - size.width / 2) < kSlide / 2 + 14;
    return at.x > size.width - kList && at.y > size.height - kTopBar - listHeight();
}

// No longer than needed, so that it covers little of the level.
float ZoneEditor::listHeight() const {
    const int count = (int)m_edit.zones.size();
    if (!s_list || !count) return 18;
    return 22 + (std::min(count, kListRows) + (count > kListRows)) * kListRow;
}

bool ZoneEditor::ccTouchBegan(CCTouch* touch, CCEvent*) {
    if (m_drag != Drag::None) return false; // another finger
    const CCPoint at = touch->getLocation();
    const auto size = CCDirector::get()->getWinSize();
    m_pressed = m_last = at;
    if (at.y > size.height - kTopBar && std::abs(at.x - size.width / 2) < kSlide / 2 + 14) { m_drag = Drag::Slide; slideTo(at.x); return true; }
    if (overBars(at)) return true;
    if (m_space || m_edit.tool() == Tool::Hand) { m_drag = Drag::Pan; return true; }
    m_drag = Drag::Tool;
    m_edit.press(toLevel(at), 1 / m_zoom, keys());
    drawZones();
    return true;
}

void ZoneEditor::ccTouchMoved(CCTouch* touch, CCEvent*) {
    const CCPoint at = touch->getLocation(), by = at - m_last;
    m_last = at;
    switch (m_drag) {
        case Drag::None: break;
        case Drag::Pan: moveView({m_view.x - by.x / m_zoom, m_view.y - by.y / m_zoom}); break;
        case Drag::Slide: slideTo(at.x); break;
        case Drag::Tool: m_edit.drag(toLevel(at), keys()); drawZones(); break;
    }
}

void ZoneEditor::ccTouchEnded(CCTouch*, CCEvent*) {
    const Drag drag = m_drag;
    m_drag = Drag::None;
    if (drag != Drag::Tool) return;
    m_edit.release();
    refresh();
}

void ZoneEditor::ccTouchCancelled(CCTouch*, CCEvent*) {
    if (m_drag == Drag::Tool) m_edit.cancel();
    m_drag = Drag::None;
    drawZones();
}

void ZoneEditor::keyDown(enumKeyCodes key, double time) {
#if GEODE_COMP_GD_VERSION < 22090
    // This version passes on the codes of Windows for these.
    if (key == KEY_OEM4) key = KEY_LeftBracket;
    if (key == KEY_OEM6) key = KEY_RightBracket;
    if ((int)key == 187) key = KEY_OEMEqual;
#endif
    if (key == KEY_Escape) { // step by step: what is being drawn, the selection, the window
        if (m_edit.busy() || !m_edit.pen().empty()) m_edit.cancel();
        else if (!m_edit.selection.empty()) m_edit.deselect();
        else { Popup::keyDown(key, time); return; }
        refresh();
        return;
    }
    if (key == KEY_Space) { m_space = true; return; }
    if (typing() || m_edit.busy()) return;
    const auto held = keys();
    const float step = held.shift ? 30.f : 1.f;
    if (held.ctrl) switch (key) {
        case KEY_Z: held.shift ? m_edit.redo() : m_edit.undo(); break;
        case KEY_Y: m_edit.redo(); break;
        case KEY_A: held.shift ? m_edit.deselect() : m_edit.selectAll(); break;
        case KEY_C: m_edit.copy(); break;
        case KEY_X: m_edit.cut(); break;
        case KEY_V: m_edit.paste({m_view.x, m_view.y}); break;
        case KEY_F: m_edit.paste({}, true); break;
        case KEY_D: m_edit.duplicate(); break;
        case KEY_OEMEqual: case KEY_Add: zoomTo(m_zoom * 1.3f, middle()); break;
        case KEY_OEMMinus: case KEY_Subtract: zoomTo(m_zoom / 1.3f, middle()); break;
        case KEY_Zero: zoomTo(1, middle()); break;
        default: return;
    } else switch (key) {
        case KEY_V: m_edit.choose(Tool::Select); break;
        case KEY_A: m_edit.choose(Tool::Direct); break;
        case KEY_P: m_edit.choose(Tool::Pen); break;
        case KEY_M: m_edit.choose(Tool::Box); break;
        case KEY_L: m_edit.choose(Tool::Ellipse); break;
        case KEY_B: m_edit.choose(Tool::Brush); break;
        case KEY_E: m_edit.choose(Tool::Eraser); break;
        case KEY_G: m_edit.choose(Tool::Gap); break;
        case KEY_H: m_edit.choose(Tool::Hand); break;
        case KEY_S: m_edit.choose(Tool::Section); break;
        case KEY_Delete: case KEY_Backspace: m_edit.tool() == Tool::Section ? m_edit.clearMark() : m_edit.remove(); break;
        case KEY_Enter: m_edit.finishPen(); break;
        case KEY_LeftBracket: resizeBrush(1 / 1.2f); break;
        case KEY_RightBracket: resizeBrush(1.2f); break;
        case KEY_Left: case KEY_ArrowLeft: m_edit.nudge(-step, 0); break;
        case KEY_Right: case KEY_ArrowRight: m_edit.nudge(step, 0); break;
        case KEY_Up: case KEY_ArrowUp: m_edit.nudge(0, step); break;
        case KEY_Down: case KEY_ArrowDown: m_edit.nudge(0, -step); break;
        default: return;
    }
    refresh();
}

void ZoneEditor::keyUp(enumKeyCodes key, double) { if (key == KEY_Space) m_space = false; }

void ZoneEditor::resizeBrush(float factor) { m_edit.brush = std::clamp(m_edit.brush * factor, 2.f, 150.f); }

void ZoneEditor::goTo(int zone) {
    const auto b = gdp::boundsOf(m_edit.zones[zone].shape);
    const auto size = CCDirector::get()->getWinSize();
    // Zooms out if the area would not fit.
    const float fits = std::min((size.width - kList - 80) / std::max(1.f, b.width()), (size.height - kTopBar - kBottomBar - 40) / std::max(1.f, b.height()));
    if (fits < m_zoom) zoomTo(fits, middle());
    moveView(CCPoint{(b.left + b.right) / 2, (b.bottom + b.top) / 2});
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
    } else if (m_edit.tool() == Tool::Select && !m_edit.selection.empty()) {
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
    const ccColor4F green{.3f, 1, .3f, 1}, gold{1, .8f, 0, 1};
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
        label->setString(fmt::format("{} {:.1f}%", which ? "End" : "Start", percent).c_str());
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

// A sentence between the tools and the switches, on two lines if it is long.
std::vector<CCLabelBMFont*> ZoneEditor::note(std::string const& words, float y, int opacity) {
    const float left = kTools + 8, width = CCDirector::get()->getWinSize().width - kSwitches - 6 - left;
    std::vector<std::string> lines{words};
    if (words.size() > 58) if (const auto cut = words.find(' ', words.size() / 2); cut != words.npos) lines = {words.substr(0, cut), words.substr(cut + 1)};
    std::vector<CCLabelBMFont*> labels;
    for (auto const& line : lines) {
        labels.push_back(text(line, "chatFont.fnt", .55f, {left, y}, {0, .5f}, width));
        labels.back()->setOpacity(opacity);
        y -= 10;
    }
    return labels;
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

TextInput* ZoneEditor::percentInput(float value, CCPoint at, float Zone::* field) {
    auto input = TextInput::create(58, "", "bigFont.fnt");
    input->setCommonFilter(CommonFilter::Float);
    input->setMaxCharCount(6);
    input->setString(fmt::format("{:g}", value));
    input->setScale(.6f);
    input->setPosition(at);
    input->setCallback([this, field](std::string const& typed) {
        if (auto number = numFromString<float>(typed)) {
            const float percent = std::clamp(number.unwrap(), 0.f, 100.f);
            m_edit.edit([=](Zone& z) { z.*field = percent; }, false, true);
            drawZones();
        }
    });
    m_ui->addChild(input, 3);
    m_inputs.push_back(input);
    return input;
}

void ZoneEditor::refresh() {
    if (m_ui) m_ui->removeFromParent();
    m_inputs.clear();
    const auto size = CCDirector::get()->getWinSize();
    m_ui = CCNode::create();
    m_ui->setContentSize(size);
    m_mainLayer->addChild(m_ui, 20);
    m_menu = CCMenu::create();
    m_menu->setPosition({0, 0});
    m_ui->addChild(m_menu, 3);

    auto bar = [&](float x, float y, float width, float height) {
        auto back = CCLayerColor::create({0, 0, 0, 215}, width, height);
        back->setPosition({x, y});
        m_ui->addChild(back, 0);
    };
    bar(0, 0, size.width, kBottomBar);
    auto lines = CCDrawNode::create();
    lines->m_bUseArea = false;
    const ccColor4F faint{1, 1, 1, .35f};
    lines->drawSegment({0, kBottomBar}, {size.width, kBottomBar}, .4f, {1, 1, 1, .8f});
    for (float x : {kTools, size.width - kSwitches}) lines->drawSegment({x, 6}, {x, kBottomBar - 6}, .3f, faint);
    m_ui->addChild(lines, 1);

    // Top: undo, redo, delete, where in the level, back
    const float top = size.height - kTopBar / 2;
    icon("GJ_undoBtn_001.png", .5f, {18, top}, [this] { m_edit.undo(); refresh(); }, m_edit.canUndo() || !m_edit.pen().empty());
    icon("GJ_redoBtn_001.png", .5f, {46, top}, [this] { m_edit.redo(); refresh(); }, m_edit.canRedo());
    icon("GJ_trashBtn_001.png", .5f, {74, top}, [this] { m_edit.remove(); refresh(); }, !m_edit.selection.empty() || !m_edit.pen().empty());
    if (auto groove = CCSprite::create("slidergroove.png")) {
        groove->setScaleX((kSlide + 12) / groove->getContentSize().width);
        groove->setScaleY(.7f);
        groove->setPosition({size.width / 2, top});
        m_ui->addChild(groove, 1);
    }
    auto thumb = CCSprite::create("sliderthumb.png");
    thumb->setScale(.7f);
    thumb->setPosition({slideLeft(), top});
    m_ui->addChild(thumb, 2);
    m_thumb = thumb;
    button("Done", "GJ_button_01.png", .5f, {size.width - 32, top}, [this] { onClose(nullptr); });

    buildTools();
    if (s_list && !m_edit.zones.empty()) bar(size.width - kList, size.height - kTopBar - listHeight(), kList, listHeight());
    buildList();
    buildProperties();
    applyView();
    drawPlays();
    drawZones();
}

CCNode* ZoneEditor::toolPicture(Tool tool) {
    auto node = CCNode::create();
    node->setContentSize({22, 22});
    auto back = NineSlice::create(tool == m_edit.tool() ? "GJ_button_02.png" : "GJ_button_04.png");
    back->setScaleMultiplier(.4f);
    back->setContentSize({22, 22});
    back->setPosition({11, 11});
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
    const auto size = CCDirector::get()->getWinSize();
    for (int i = 0; i < (int)Tool::Count; ++i) {
        auto picture = toolPicture((Tool)i);
        picture->setScale(1.15f);
        auto item = CCMenuItemExt::createSpriteExtra(picture, afterClick([this, i] { m_edit.choose((Tool)i); refresh(); }));
        item->setPosition({17 + 27.f * (i % 5), kBottomBar - 6 - kToolRow * (i / 5 + .5f)});
        m_menu->addChild(item);
    }
    const float y = (size.height + kBottomBar) / 2; // at the left edge, where the game's editor has them
    icon("GJ_zoomInBtn_001.png", .6f, {18, y + 14}, [this] { zoomTo(m_zoom * 1.3f, middle()); });
    icon("GJ_zoomOutBtn_001.png", .6f, {18, y - 14}, [this] { zoomTo(m_zoom / 1.3f, middle()); });
}

// All areas of the level. A click selects one and goes there.
void ZoneEditor::buildList() {
    const auto size = CCDirector::get()->getWinSize();
    const float left = size.width - kList, top = size.height - kTopBar;
    auto const& zones = m_edit.zones;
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

void ZoneEditor::buildProperties() {
    const auto size = CCDirector::get()->getWinSize();
    const float left = kTools + 8, high = 60, low = 37, last = 14, right = size.width - kSwitches - 6;
    char const *on = "GJ_button_02.png", *off = "GJ_button_01.png";

    // Right: what new points stick to, and what is shown.
    button(s_grid == 30 ? "Grid 1" : s_grid > 0 ? "Grid 1/2" : "Grid off", s_grid > 0 ? on : off, .4f, {size.width - kSwitches / 2, high}, [this] {
        m_edit.grid = s_grid = s_grid == 30 ? 15 : s_grid == 15 ? 0 : 30;
        refresh();
    });
    button("Snap to blocks", s_snapToObjects ? on : off, .34f, {size.width - kSwitches / 2, low}, [this] { m_edit.snapToObjects = s_snapToObjects = !s_snapToObjects; refresh(); });
    button("Decoration", s_decoration ? on : off, .38f, {size.width - kSwitches / 2, last}, [this] {
        s_decoration = !s_decoration;
        for (auto& [_, column] : m_columns) for (auto node : column) node->removeFromParent();
        m_columns.clear();
        refresh();
    });

    if (m_edit.tool() == Tool::Brush || m_edit.tool() == Tool::Eraser) {
        text(fmt::format("Size {:.1f}", m_edit.brush / 15), "bigFont.fnt", .3f, {left + 160, high}, {0, .5f}, 50);
        button("-", off, .4f, {left + 222, high}, [this] { resizeBrush(1 / 1.2f); refresh(); });
        button("+", off, .4f, {left + 242, high}, [this] { resizeBrush(1.2f); refresh(); });
    }

    if (m_edit.tool() == Tool::Section) { buildPart(); return; }
    if (m_edit.selection.empty()) {
        static constexpr char const* hints[] = {
            "Click an area, or drag a frame around several. Shift adds, Ctrl reaches the one behind.",
            "Drag points or sides. Drag a frame around several points. Delete removes them.",
            "Click corner after corner, then the green one. On a selected area: click a side to add a point, a point to remove it.",
            "Drag a box over the way that must not be taken. A click fills one cell. Shift: square, Alt: from the centre.",
            "Drag an ellipse over the way that must not be taken. Shift: circle, Alt: from the centre.",
            "Paint over the way that must not be taken. Painting on from a selected area makes it larger. Shift: straight.",
            "Rub parts of areas away. Only the selected ones, if there are any.",
            "Click between floor and ceiling to close the way there, or drag along it.",
            "Drag to look around. Holding Space does the same with every tool.", ""};
        text(gdp::toolName(m_edit.tool()), "goldFont.fnt", .45f, {left, high}, {0, .5f});
        if (m_edit.pen().size() >= 3) button("Close shape", "GJ_button_01.png", .4f, {left + 190, high}, [this] { m_edit.finishPen(); refresh(); });
        note(hints[(int)m_edit.tool()], low + 5);
        note("Wheel: up and down, with Shift sideways, with Ctrl zoom. Ctrl+Z undo, Ctrl+C / V copy and paste, [ ] brush size, arrow keys move.", low - 18, 150);
        return;
    }

    auto const& zone = m_edit.zones[m_edit.selection.back()];
    const int count = (int)m_edit.selection.size();
    auto act = [this](auto command) { return [this, command] { command(m_edit); refresh(); }; };
    using Edit = gdp::ZoneEdit;
    // First row: when the area counts.
    button(zone.on ? "On" : "Off", zone.on ? "GJ_button_01.png" : "GJ_button_06.png", .4f, {left + 14, high}, act([value = !zone.on](Edit& e) { e.edit([=](Zone& z) { z.on = value; }); }));
    button(zone.locked ? "Locked" : "Lock", zone.locked ? on : off, .4f, {left + 54, high}, act([value = !zone.locked](Edit& e) { e.edit([=](Zone& z) { z.locked = value; }, true); }));
    button(zone.players == 3 ? "Both icons" : zone.players == 1 ? "Icon 1" : "Icon 2", off, .4f, {left + 112, high}, // for dual parts
        act([value = (uint8_t)(zone.players == 3 ? 1 : zone.players == 1 ? 2 : 3)](Edit& e) { e.edit([=](Zone& z) { z.players = value; }); }));
    // For levels that come back to the same place.
    text("From", "bigFont.fnt", .3f, {left + 154, high}, {0, .5f});
    percentInput(zone.from, {left + 196, high}, &Zone::from);
    text("% to", "bigFont.fnt", .3f, {left + 217, high}, {0, .5f});
    percentInput(zone.to, {left + 264, high}, &Zone::to);
    text("%", "bigFont.fnt", .3f, {left + 285, high}, {0, .5f});
    text(count == 1 ? "1 area" : fmt::format("{} areas", count), "chatFont.fnt", .5f, {right, last}, {1, .5f});
    // Second row: what can be done with it. With Shift in small steps.
    float x = left, y = low;
    auto place = [&](char const* caption, char const* bg, std::function<void()> action) {
        auto item = button(caption, bg, .38f, {0, low}, std::move(action));
        const float width = item->getScaledContentSize().width;
        if (x + width > right) { x = left; y = last; }
        item->setPosition({x + width / 2, y});
        x += width + 4;
    };
    place("Grow", off, [this] { m_edit.grow(keys().shift ? 1.f : 7.5f); refresh(); });
    place("Shrink", off, [this] { m_edit.grow(keys().shift ? -1.f : -7.5f); refresh(); });
    if (count > 1) {
        place("Unite", off, act([](Edit& e) { e.unite(); }));
        place("Cut out", off, act([](Edit& e) { e.cutOut(); }));
    }
    place("Flip X", off, act([](Edit& e) { e.mirror(true); }));
    place("Flip Y", off, act([](Edit& e) { e.mirror(false); }));
    place("Copy", off, act([](Edit& e) { e.duplicate(); }));
    place("Delete", "GJ_button_06.png", act([](Edit& e) { e.remove(); }));
}

// Where the part that is analysed starts and ends.
void ZoneEditor::buildPart() {
    const auto size = CCDirector::get()->getWinSize();
    const float left = kTools + 8, high = 60, low = 37, last = 14, right = size.width - kSwitches - 6;
    char const *on = "GJ_button_02.png", *off = "GJ_button_01.png";
    const bool end = m_edit.placingEnd;
    auto const& part = m_edit.part;
    auto const& route = m_edit.route;
    const int index = m_edit.markIndex(end);
    auto choose = [this](bool which) { return [this, which] { m_edit.placingEnd = which; goToMark(); refresh(); }; };
    button("Start", end ? off : on, .42f, {left + 18, high}, choose(false));
    button("End", end ? on : off, .42f, {left + 58, high}, choose(true));

    auto input = TextInput::create(62, "", "bigFont.fnt");
    input->setCommonFilter(CommonFilter::Float);
    input->setMaxCharCount(6);
    input->setString(fmt::format("{:.1f}", end ? part.to : part.from));
    input->setScale(.6f);
    input->setPosition({left + 100, high});
    input->setCallback([this](std::string const& typed) {
        if (auto number = numFromString<float>(typed)) {
            m_edit.placeAt(std::clamp(number.unwrap(), 0.f, 100.f));
            goToMark();
            drawZones();
        }
    });
    m_ui->addChild(input, 3);
    m_inputs.push_back(input);
    text("%", "bigFont.fnt", .3f, {left + 121, high}, {0, .5f});

    // The same place several times: which one is meant.
    float x = left + 136;
    const auto all = gdp::passes(route, m_edit.mark(end));
    if (all.size() > 1 && (end ? part.end.has_value() : part.start.has_value())) {
        const int at = (int)(std::find(all.begin(), all.end(), index) - all.begin());
        button("<", off, .36f, {x + 6, high}, [this] { m_edit.nextPass(-1); refresh(); });
        text(fmt::format("Pass {} of {}", at + 1, all.size()), "bigFont.fnt", .28f, {x + 48, high}, {.5f, .5f}, 66);
        button(">", off, .36f, {x + 90, high}, [this] { m_edit.nextPass(1); refresh(); });
        x += 104;
    }
    if (!end) {
        button("State", part.start && part.start->own ? on : off, .4f, {x + 18, high}, [this] {
            auto start = m_edit.part.start;
            const int i = m_edit.markIndex(false);
            if (!start && i >= 0) start = gdp::startFrom(m_edit.route, i);
            StartPanel::open(start, [self = Ref(this)](std::optional<StartAt> at) {
                if (!self->getParent()) return;
                if (at) {
                    const Point place{at->x, at->y + gdp::kGroundY};
                    const auto all = gdp::passes(self->m_edit.route, place);
                    if (gdp::indexOf(self->m_edit.route, *at) < 0 || at->pass >= (int)all.size()) at->pass = std::max(0, gdp::nearest(self->m_edit.route, all, place));
                }
                self->m_edit.setStart(at);
                self->refresh();
            });
        });
        x += 40;
    }
    if (end ? part.end.has_value() || part.to < 100 : part.start.has_value()) {
        button("Clear", "GJ_button_06.png", .4f, {x + 18, high}, [this] { m_edit.clearMark(); refresh(); });
        x += 40;
    }

    std::string line;
    if (!end) {
        gdp::Place p = index >= 0 ? route[index] : gdp::Place{};
        const auto s = part.start ? *part.start : index >= 0 ? gdp::startFrom(route, index) : StartAt{};
        static constexpr char const* speeds[] = {"0.5x", "1x", "2x", "3x", "4x"};
        line = fmt::format("{}, {}{}{}{}{}{}", gdp::modeName(s.mode), speeds[std::clamp(s.speed, 0, 4)], s.mini ? ", mini" : "", s.dual ? ", dual" : "", s.flipped ? ", upside down" : "", s.reverse ? ", reverse" : "", s.sideways ? ", rotated" : "");
        line += s.own ? "  (set by hand)" : p.flown ? "  (as you played it)" : p.unsure ? "  (a guess: there were several portals to choose from. Check it with State.)" : "  (from the portals before it)";
    }
    const bool wrong = part.end ? gdp::passesUntil(route, part) < 1 : part.to <= part.from;
    if (wrong) line = "The end lies before the start.";
    if (!line.empty()) {
        for (auto label : note(line, low + 5)) if (wrong) label->setColor({255, 120, 120});
    } else note("Click or drag to set the end. The arrow shows which way the player comes past.", low + 5);
    note("Drag the green box or the yellow line, or click a free place. White: how you have played it, as far as you survived.", low - 18, 150);
}
