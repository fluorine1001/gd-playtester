// Drawing and changing forbidden areas with the tools of a vector drawing program (the keys and habits
// are Adobe Illustrator's). Knows nothing about the game or the screen, so it can be tested on its own.
#pragma once
#include "Route.hpp"
#include <functional>

namespace gdp {

enum class Tool { Select, Direct, Pen, Box, Ellipse, Brush, Eraser, Gap, Hand, Section, Count };

constexpr float kMarkReach = 90; // half the length of the line that marks the end

class ZoneEdit {
public:
    struct Keys { bool shift = false, alt = false, ctrl = false; };
    struct Anchor { int zone, ring, point;
        // Written out: with a defaulted one, std::find in the Windows library does not compile for this size.
        bool operator==(Anchor const& o) const { return zone == o.zone && ring == o.ring && point == o.point; } };

    std::vector<Zone> zones;            // later ones lie in front
    std::vector<int> selection;         // ascending
    std::vector<Anchor> anchors;        // chosen points, Direct tool
    float brush = 10;                   // radius of brush and eraser
    float grid = 30;                    // 0 = off
    bool snapToObjects = true;
    std::vector<Object> objects;        // of the level: for snapping and for the gap tool
    float bottom = 0, top = 3000;       // of the level

    // The start and the end of the part that is analysed, with the section tool.
    Part part;
    float begin = 0;                    // where the game starts if no start is chosen
    std::optional<StartAt> levelStart;  // the start position of the level itself, if that is there
    Route route;                        // to know which moment a place stands for
    bool placingEnd = false;            // what a click on a free place sets

    Tool tool() const { return m_tool; }
    void choose(Tool tool);             // finishes a shape begun with the pen

    // The pointer. `pixel` is the size of a screen pixel in the level: what counts as "near" is measured on screen.
    // With any drawing tool, holding Ctrl selects instead; and what has just been drawn can be moved and scaled at once.
    void press(Point at, float pixel, Keys keys);
    void drag(Point at, Keys keys);
    void release();
    void cancel();                      // back to how it was before the press; also drops an unfinished shape
    bool busy() const { return m_drag != Drag::None; }
    bool framing() const { return m_drag == Drag::Marquee || m_drag == Drag::Place; } // nothing was hit: a drag may as well move the view

    // --- commands for the selection; locked areas stay as they are ---
    void selectAll();
    void deselect();
    void toggle(int zone, bool add);    // from the list
    // Selects the area at a place, with any tool; again: the one behind it. Nothing there: deselects.
    void pick(Point at, float pixel, bool add);
    void step(int by);                  // to the next area along the level
    void remove();                      // chosen points, the last point of the pen, or whole areas
    void copy();
    void cut();
    void paste(Point middle, bool inPlace = false);
    void duplicate();
    void nudge(float dx, float dy);
    void grow(float by);
    void unite();
    void cutOut();                      // the front area is taken out of the others
    void mirror(bool sideways);
    void edit(std::function<void(Zone&)> const& change, bool evenLocked = false, bool sameStep = false);
    void finishPen();
    bool undo();
    bool redo();
    bool canUndo() const { return !m_undo.empty(); }
    bool canRedo() const { return !m_redo.empty(); }
    bool canPaste() const { return !m_clipboard.empty(); }

    // --- commands for the start or, with `placingEnd`, the end ---
    void placeAt(float percent);        // several in a row (typing, dragging) are undone together, until endStep
    void endStep() { m_sameStep = false; }
    void placeMark(Point at, bool end); // exactly there
    void changeStart(std::function<void(StartAt&)> const& change, bool sameStep = false); // by hand; it keeps that from then on
    StartAt startNow() const;           // the one that is set, even if switched off, or else the state where the part begins
    void typePlace(std::optional<float> x, std::optional<float> y); // of the start, above the ground
    void followRoute();                 // the state is again the one the player has there
    void nextPass(int by);              // at a place that is passed several times
    void setStart(std::optional<StartAt> start); // with a state chosen by hand
    void clearMark();
    void switchStart();                 // off or on again, with everything that was chosen
    int markIndex(bool end) const { return end ? endOf(route, part) : startOf(route, part); } // in the route; -1: not on it
    Point mark(bool end) const;         // where it stands

    // --- for drawing it ---
    std::vector<Point> const& pen() const { return m_pen; }
    Rings preview() const;              // what is being drawn right now
    bool marquee(Bounds& area) const;
    Bounds frame() const;               // around the selection
    // Handles of the frame, by side: -1, 0, 1. (0, 0) is the one that rotates.
    Point handle(int x, int y, float pixel) const;

private:
    enum class Drag { None, Move, Scale, Rotate, Marquee, Anchors, Pen, Draw, Mark, Place };
    Tool m_tool = Tool::Select;
    Tool m_using = Tool::Select;        // since the press
    Drag m_drag = Drag::None;
    std::vector<Zone> m_start;          // before the press
    std::vector<int> m_startSelection;
    Point m_from, m_to;                 // pointer at the press and now
    float m_pixel = 1;
    bool m_moved = false, m_again = false, m_copied = false, m_sameStep = false;
    Keys m_keys;
    int m_x = 0, m_y = 0, m_hit = -1;   // handle; area under the pointer
    Bounds m_frame;
    Point m_grabbed;                    // chosen point that follows the pointer
    std::vector<Point> m_line, m_pen;
    std::vector<Zone> m_clipboard;
    struct Shot { std::vector<Zone> zones; Part part; };
    std::vector<Shot> m_undo, m_redo;
    Part m_startPart;                   // before the press

    void commit(std::vector<Zone> before);
    void commit(Shot before);
    bool onMark(Point p, bool end) const;
    void putMark(Point at, bool snap);
    bool atLevelStart() const { return !part.start && levelStart && part.from == begin; }
    bool selected(int i) const;
    void select(int i);
    int zoneAt(Point p, int below) const;
    bool anchorAt(Point p, Anchor& out) const;
    bool edgeAt(Point p, Anchor& out, Point& on) const;
    void insert(Zone zone);
    void moveSelection(Point by);
    bool snapAxis(float& value, float other, bool sideways) const;
    Point snapped(Point p) const;
    Rings corners(Keys keys) const;     // box or ellipse from the pointer
    void finishDrawing();
    void restoreAfter(Shot other);
};

char const* toolName(Tool tool);

} // namespace gdp
