#pragma once
#include "../core/ZoneEdit.hpp"
#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/utils/Keyboard.hpp>
#include <chrono>
#include <functional>
#include <map>

// Shows the level and lets the user draw areas that plays must not touch, and set where the part starts and ends.
class ZoneEditor : public geode::Popup {
public:
    // `closed` is told whether the areas and whether the start or the end are different from before.
    using Closed = std::function<void(bool areas, bool part)>;
    static void open(Closed closed, bool section = false); // `section`: begins with start and end

protected:
    enum class Drag { None, Pan, Line, LineMark, Tool };

    bool init(Closed closed, bool section);
    void onClose(cocos2d::CCObject*) override;
    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent*) override;
    void ccTouchMoved(cocos2d::CCTouch* touch, cocos2d::CCEvent*) override;
    void ccTouchEnded(cocos2d::CCTouch* touch, cocos2d::CCEvent*) override;
    void ccTouchCancelled(cocos2d::CCTouch* touch, cocos2d::CCEvent*) override;
    void keyDown(cocos2d::enumKeyCodes key, double time) override;
    void keyUp(cocos2d::enumKeyCodes key, double time) override;
#if GEODE_COMP_GD_VERSION >= 22090
    bool scrollWheel(float y, float x) override;
#else
    void scrollWheel(float y, float x) override;
#endif

    // --- the level ---
    struct Item { GameObject* object; char const* frame; float x, y, turnX, turnY, scaleX, scaleY; bool flipX, flipY, matters, there; int layer, order; gdp::Object box; };
    std::map<int, std::vector<Item>> m_items;           // by column of the level
    std::map<int, std::vector<cocos2d::CCNode*>> m_columns; // the ones on screen
    void collect(PlayLayer* layer);
    std::vector<cocos2d::CCNode*> buildColumn(std::vector<Item> const& items);
    void loadColumns();
    void drawPlays();                                   // the ones that no area closes
    cocos2d::CCDrawNode* m_plays = nullptr;

    // --- the view ---
    cocos2d::CCNode* m_world = nullptr;
    cocos2d::CCNode* m_objects = nullptr;
    cocos2d::CCNode* m_ground = nullptr;
    cocos2d::CCDrawNode* m_grid = nullptr;
    cocos2d::CCDrawNode* m_overlay = nullptr;
    cocos2d::CCDrawNode* m_marks = nullptr;             // start, end and the way between them
    cocos2d::CCLabelBMFont* m_names[2] = {};
    cocos2d::CCNode* m_ui = nullptr;
    cocos2d::CCMenu* m_menu = nullptr;
    cocos2d::CCPoint m_view;                            // level position in the middle of the screen
    float m_zoom = 1;
    float m_left = 0, m_right = 1000, m_bottom = 0, m_top = 600; // what the view can reach
    cocos2d::CCPoint middle() const;
    gdp::Point toLevel(cocos2d::CCPoint screen) const;
    void moveView(cocos2d::CCPoint to);
    void zoomTo(float zoom, cocos2d::CCPoint around);
    void applyView();
    void frameOn(gdp::Bounds const& part, float most);
    void fit();
    void goToPercent(float percent);
    void everyFrame(float time);

    // --- the areas ---
    gdp::ZoneEdit m_edit;                               // what the tools do
    std::vector<gdp::Zone> m_before;
    gdp::Part m_partBefore;
    bool m_straight = true;                             // the level never passes a place twice
    Drag m_drag = Drag::None;
    cocos2d::CCPoint m_pressed, m_last;                 // on screen
    bool m_space = false, m_moved = false, m_points = false; // the points were reached with a double click
    std::chrono::steady_clock::time_point m_clicked;
    cocos2d::CCPoint m_clickedAt;
    geode::ListenerHandle m_buttons;                    // right and middle
    bool m_panning = false, m_panned = false;
    cocos2d::CCPoint m_panFrom, m_panLast;
    bool mouseButton(geode::MouseInputData const& data);
    int m_page = 0;                                     // of the list
    static inline bool s_decoration = true, s_list = false, s_snap = true;
    static inline float s_grid = 30, s_brush = 10;
    static inline gdp::Tool s_tool = gdp::Tool::Box;

    static gdp::ZoneEdit::Keys keys();
    void goTo(int zone);                                // brings it into view
    void resizeBrush(float factor);
    void drawZones();
    void drawPart();
    void goToMark();

    // --- the bars ---
    void refresh();
    void buildTools();
    void buildList();
    void buildHint();
    void buildHelp();
    void buildProperties();
    void openMode(bool section);
    void buildPart();
    bool overBars(cocos2d::CCPoint at) const;
    void bar(float x, float y, float width, float height);
    std::vector<cocos2d::CCRect> m_bars;                // what is under them cannot be clicked
    bool m_help = false;
    CCMenuItemSpriteExtra* button(char const* caption, char const* bg, float scale, cocos2d::CCPoint at, std::function<void()> action);
    CCMenuItemSpriteExtra* block(std::string const& caption, char const* bg, cocos2d::CCSize size, cocos2d::CCPoint at, std::function<void()> action);
    void picture(char const* frame, char const* caption, cocos2d::CCSize size, cocos2d::CCPoint at, bool chosen, std::function<void()> action);
    void icon(char const* frame, float scale, cocos2d::CCPoint at, std::function<void()> action, bool enabled = true);
    cocos2d::CCNode* toolPicture(gdp::Tool tool);
    std::function<void(cocos2d::CCObject*)> afterClick(std::function<void()> action);
    cocos2d::CCLabelBMFont* text(std::string const& s, char const* font, float scale, cocos2d::CCPoint at, cocos2d::CCPoint anchor, float maxWidth = 0);
    void number(float value, int decimals, float width, cocos2d::CCPoint at, std::function<void(float)> change);
    bool typing() const;
    std::vector<geode::TextInput*> m_inputs;

    // --- the line of the whole level ---
    cocos2d::CCDrawNode* m_line = nullptr;
    std::vector<std::pair<float, float>> m_closedParts; // percentages at which there are areas
    float m_linePercent = 0;                            // under the pointer
    float lineX(float percent) const;
    int markOnLine(cocos2d::CCPoint at) const;
    void findClosed();
    void drawLine();

    Closed m_closed;
};
