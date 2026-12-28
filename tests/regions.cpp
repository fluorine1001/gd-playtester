// The regions that get through (Region.hpp) against the complete search, with a game that is only imitated. It shows that the
// ranges are put together correctly, not how the real game behaves.
#define main native_main
#include "native.cpp"
#undef main
#include "../src/core/Reach.hpp"
#include "../src/core/Region.hpp"

int main() {
    for (Mode mode : {Mode::Cube, Mode::Ball, Mode::Wave}) for (float shift : {0.f, 13.f, 26.f}) {
        Section section; World world = layout(mode, section);
        for (auto& o : world.objects) if (o.kind == Kind::Hazard && o.x > 700) o.y += shift;
        world.build();
        Simulator plan(world); Other other{world, {}, 0}; other.world.build();
        Fake game(plan, other); plan.game = &game; section.start.shot = Fake::keep(section.start);
        ReachOptions o; o.tries = 300'000;
        const auto way = reach(plan, section, o);
        const long long before = game.steps();
        Game::study = shift == 0;
        const auto all = regions(plan, section);
        CHECK(!all.wrong && !Game::study == !all.checked, "%lld of %lld looked up are wrong", all.wrong, all.checked);
        printf("%-5s %2.0f: %s after %lld states in %.1f s; %lld steps, %s\n", modeName(mode), shift, way.verdict == ReachResult::Verdict::Found ? "found" : way.verdict == ReachResult::Verdict::Impossible ? "impossible" : "open", way.states, way.seconds, game.steps() - before, all.text().substr(0, 420).c_str());
        CHECK(all.complete, "not complete");
        CHECK(way.verdict != ReachResult::Verdict::Found || all.through, "a way was missed");
        CHECK(way.verdict != ReachResult::Verdict::Impossible || !all.through, "there is none");
        CHECK(!all.through || !all.buttons.empty(), "the way does not work");
        Game::study = false;
        for (int most : {1, 8, 200}) {
            const auto one = regions(plan, section, 0, nullptr, {}, most);
            printf("  %d together: %s\n", most, one.text().substr(0, 330).c_str());
            CHECK(one.complete && one.through == all.through && one.buttons.empty() != one.through, "%d together: %s", most, one.why.c_str());
        }
    }
    // Little room, and at last none: ships through gaps that few speeds fit.
    for (float gap : {60.f, 40.f, 34.f, 29.f}) {
        Section section; World world; int uid = 1;
        auto add = [&](float x, float y, float w, float h) { Object o; o.uid = uid++; o.kind = Kind::Hazard; o.x = x; o.y = y; o.w = w; o.h = h; world.objects.push_back(o); };
        section.start.p1.mode = Mode::Ship; section.start.p1.y = 200; section.endX = 110;
        for (int i = 0; i < 2; ++i) { const float at = 200 + (i % 2 ? 8.f : -6.f); add(40 + 40.f * i, at + gap / 2 + 400, 6, 800); add(40 + 40.f * i, at - gap / 2 - 400, 6, 800); }
        world.build();
        Simulator plan(world); Other other{world, {}, 0}; other.world.build();
        Fake game(plan, other); plan.game = &game; section.start.shot = Fake::keep(section.start);
        const auto all = regions(plan, section);
        printf("ship, gap %.0f: %s\n", gap, all.text().substr(0, 200).c_str());
        CHECK(all.complete, "not complete");
        for (int most : {1, 20}) {
            const auto one = regions(plan, section, 0, nullptr, {}, most);
            printf("  %d together: %s\n", most, one.text().substr(0, 230).c_str());
            CHECK(one.complete && one.through == all.through && one.buttons.empty() != one.through, "%d together: %s", most, one.why.c_str());
        }
    }
    // Objects that reach further than expected, for a UFO: nobody may be taken to be in the open, or to land like others, who is not.
    {
        Section section; World world = layout(Mode::Ufo, section);
        Simulator plan(world); Other other{world, {}, 0};
        for (auto& o : other.world.objects) if (o.kind == Kind::Hazard) { o.w += 4; o.h += 4; }
        other.world.build();
        Fake game(plan, other); plan.game = &game; section.start.shot = Fake::keep(section.start);
        Game::study = true;
        const auto one = regions(plan, section, 60, nullptr, {}, 50);
        Game::study = false;
        printf("larger: %s\n", one.text().substr(0, 230).c_str());
        CHECK(one.through && !one.buttons.empty() && one.checked && !one.wrong, "%lld of %lld looked up are wrong", one.wrong, one.checked);
    }
    // Two players, and gameplay that is turned on the way: more than a height.
    for (int kind = 0; kind < 2; ++kind) {
        Section section; World world;
        if (kind) {
            int uid = 1;
            auto add = [&](Kind k, float x, float y, float w, float h) -> Object& { Object o; o.uid = uid++; o.kind = k; o.x = x; o.y = y; o.w = w; o.h = h; world.objects.push_back(o); return world.objects.back(); };
            section.start.p1.y = 105; section.start.p1.grounded = true;
            add(Kind::Rotate, 300, 300, 30, 600).toSideways = true;
            add(Kind::Solid, 240, 900, 30, 1400); add(Kind::Solid, 400, 900, 30, 1400);
            section.endX = 700; section.endSideways = true; section.endTurns = 1;
        } else { world = layout(Mode::Cube, section); section.start.dual = true; section.start.p2 = section.start.p1; }
        world.build();
        Simulator plan(world); Other other{world, {}, 0}; other.world.build();
        Fake game(plan, other); plan.game = &game; section.start.shot = Fake::keep(section.start);
        const auto all = regions(plan, section);
        printf("%s: %s\n", kind ? "turned" : "two players", all.text().substr(0, 420).c_str());
        CHECK(all.complete && all.through && !all.buttons.empty(), "no way");
    }
    puts(failures ? "FAILED" : "ok");
    return failures != 0;
}
