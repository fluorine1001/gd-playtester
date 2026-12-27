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
    }
    puts(failures ? "FAILED" : "ok");
    return failures != 0;
}
