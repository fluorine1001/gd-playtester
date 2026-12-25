// Drawing and changing forbidden areas with the tools of a vector drawing program (the keys and habits
// are Adobe Illustrator's). Knows nothing about the game or the screen, so it can be tested on its own.
#pragma once
#include "Zones.hpp"
#include <functional>

namespace gdp {

enum class Tool { Select, Direct, Pen, Box, Ellipse, Brush, Eraser, Gap, Hand, Count };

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

    Tool tool() const { return m_tool; }
    void choose(Tool tool);             // finishes a shape begun with the pen

    // The pointer. `pixel` is the size of a screen pixel in the level: what counts as "near" is measured on screen.
    void press(Point at, float pixel, Keys keys);
    void drag(Point at, Keys keys);
    void release();
    void cancel();                      // back to how it was before the press; also drops an unfinished shape
    bool busy() const { return m_drag != Drag::None; }

    // --- commands for the selection; locked areas stay as they are ---
    void selectAll();
    void deselect();
    void toggle(int zone, bool add);    // from the list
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

    // --- for drawing it ---
    std::vector<Point> const& pen() const { return m_pen; }
    Rings preview() const;              // what is being drawn right now
    bool marquee(Bounds& area) const;
    Bounds frame() const;               // around the selection
    // Handles of the frame, by side: -1, 0, 1. (0, 0) is the one that rotates.
    Point handle(int x, int y, float pixel) const;

private:
    enum class Drag { None, Move, Scale, Rotate, Marquee, Anchors, Pen, Draw };
    Tool m_tool = Tool::Select;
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
    std::vector<std::vector<Zone>> m_undo, m_redo;

    void commit(std::vector<Zone> before);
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
    void restoreAfter(std::vector<Zone> zones);
};

char const* toolName(Tool tool);

} // namespace gdp
