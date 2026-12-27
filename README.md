# Playtester

A Geometry Dash (2.2091 or 2.2081, Windows) mod for Geode that helps creators playtest: it finds every type of
play through a part of a level, lets you watch each one, and rates how hard it is.

## Use

1. Play the level and pause where the part should start. Press **Playtest**, then **Set here** next to *Start*
   (this places a practice checkpoint). Without it, the part starts at the last checkpoint or the level start.
   **Start pos** instead opens the level, where the start can be put anywhere with any gamemode, speed and so on, like
   the start position object of the editor; Y counts from the ground.
   The percentage can also be typed: the part then starts there in the state the player has at that moment.
   All percentages are places in the whole level. After a start position or a practice checkpoint, *Start* shows where
   that one is, not 0.
2. Type the end percentage, or pause there and press **Set here** next to *End*.
3. **Analyze.** The game flies through the part once to record moving objects, and once more for every trigger
   orb and touch trigger to see what it does, and once with the button going up and down, to compare the physics
   with. Then the search runs, and the game's own functions work out every step of it (see *The game's physics*). The
   level stands still meanwhile, except for flights that the search needs. At last every play found is flown once more like any other attempt; what does not get
   through is left out. (Mod settings: *Try plays in the game*.)
4. Pick a type on the left. **Play** shows it in the game. Green ones got through in the game; **Check all**
   flies them all again at a speed one can watch.
5. If there is no way through, the window says where every play ends, at which object, and whether it is only a
   matter of clicking faster than the limit. **Watch furthest try** shows how far one gets. A report of the part
   is saved in the mod's folder `reports` (**Open report**); `tests/replay.cpp` repeats the search from it.

## Keeping results

The last result of a level stays until the next analysis is through or it is cleared: when the level is left, when the game
is closed, and when the start, the end or the no-go areas are changed. An analysis that is stopped or fails leaves it in
place. It is back as soon as **Playtest** is pressed. If another part has been set up meanwhile, the line at the bottom says which part the result
is about; **Play** and **Check all** go there and set that part up again.

**Save/Load** keeps results under a name, any number per level, lists them and clears the one that is shown. The files are in the mod's folder `results`.
They hold the plays, their ratings and marks, how they went in the game, and the part. The overall rating is worked out again
from them (`src/core/Saved.hpp`). The window says so when the level or its no-go areas have changed since.

The game cannot keep practice checkpoints. A result that began at one is played from a start position with the same place, gamemode and speed once
the level has been left, so what was moving or falling at that moment may be different. Results that begin at a **Start pos** or at the
beginning of the level do not have this problem.

## Editing in the level

**Edit in level** in the window shows the level like the game's editor: blocks, hitboxes, the plays found so far. What is
drawn there is closed: a play whose hitbox touches an area does not count. After **Done** the search runs again at once,
without another scan if there has been one. Areas are saved per level (levels that were never uploaded: by name).

The screen has two modes (Tab switches): **Areas**, with the tools at the left, and **Start and end**, with the start
settings at the right. The line at the bottom is the whole level: areas in red, a flag for the start and one for the end.
Click or drag on it to go somewhere, drag a flag to move it (Shift: ten times as fine). F1 lists all of the following.

| Mouse | |
| --- | --- |
| Right or middle drag, Space + drag | moves the view, with every tool; so does dragging beside everything with Selection |
| Wheel | zooms at the pointer; Shift: sideways, Alt: up and down or the size of the brush |
| Click | selects an area; beside it: deselects. Shift adds or takes away. Double click: its points |
| Right click | selects with every tool; again: the area behind; with the pen: closes the shape |
| Shift or Ctrl + drag | selects all areas in a frame; holding Ctrl selects while a drawing tool is chosen |
| Dragging a selected area | moves it (Shift: straight, Alt: a copy); its handles scale (Shift: in proportion, Alt: from the centre) and rotate (Shift: 15° steps) |

| Key | Tool | |
| --- | --- | --- |
| V, A | Selection, points | points, several points or whole sides |
| M, L | Rectangle, ellipse | what was just drawn can be moved and scaled at once |
| P | Pen | corner after corner; on a selected area it adds points to sides and removes points |
| B, E | Brush, eraser | [ and ] change the size; painting on from a selected area makes it larger |
| G | Fill gap | one click closes the way between floor and ceiling; dragging follows their shape |

Q and W go through the areas, F shows the selection or the part from start to end, X switches areas on and off, K locks
them, [ and ] shrink and grow them, arrow keys move them by 1 (Shift: 30, Alt: 0.1), N switches snapping. Ctrl+C / X / V
(at the pointer), Ctrl+F (same place), Ctrl+D, Ctrl+A, Ctrl+Z / Ctrl+Shift+Z and Delete do what they do elsewhere. An area can be
limited to one icon of a dual, and to a range of percentages, for levels that come back to the same place. Objects that
move are drawn where the player meets them once the part has been scanned.

The setting **Save editor screens** writes the layout of the game's editor and of this one to `ui/` in the save folder of the
mod when they are opened: places, sizes and names of the pictures, not the pictures themselves.

### Start and end

Left click sets the start, right click the end; Ctrl + drag sets both in one go. Both can be dragged, here (the end at any
height) and on the line at the bottom. I and O set
them at the pointer in either mode. They stand exactly where they are put; only with Shift they snap to blocks and the
grid. Percentages and coordinates can be typed.

The panel has everything the start position of the game's editor has: gamemode, speed, mini, dual, flipped gravity, mirror,
reverse, rotated gameplay, reset camera, target order, target channel and disable, in 2.2091 also free mode and the vertical
speed. A new start begins with what the player has at that place, from your own play or from the portals before it. As soon as
one of the settings is changed by hand, all of them stay as they are, wherever the start is moved. **Fill in from level** goes
back.

If the level passes the same place several times, the pass nearest to the click is taken and **<** and **>** pick another
one. Your own play is drawn as far as you survived and no area closes it. Plays found by the search disappear as soon as an
area closes them.

## How it works

`src/core` has no game code and is tested on its own (`tests/`).

* **Sim** - player physics at 240 steps per second.
* **Reach** - looks for one way through and misses none, see *Why no way is missed*.
* **Search** - once there is a way, looks for the other types: explores reachable states step by step and merges practically equal ones, removes states
  that cannot reach the end, and splits the rest into types. Where the way is lost, it goes back and looks again in
  finer detail, down to single steps. Every listed play is simulated again from start to end without merging.
* **Types** - what makes two plays different is the way they take, not their clicks. They are of the same type if
  * they pass every obstacle on the same side. An empty space counts as an obstacle where a row of three blocks would
    fit in between; so do places from which there is no way to the end.
  * they use the same orbs, pads, teleports, triggers and portals, in whatever order. Left out are orbs and pads that
    change nothing about the way, gravity portals where a click turns gravity anyway (ball, spider, swing), and copies
    placed on top of each other, which count as one.

  The play shown for a type is the one with the least superfluous input, and every input is put in the middle of its
  timing window where that costs no other input.
* **Game** - the game's own physics in place of **Sim**, see below. The search threads hand in what they want to try.
* **Prove** - flies the plays in the game. The mod only flies them, once, and leaves out what dies. The rest of it
  is for plays that a simulation has found: the simulated player follows the real one; when they come apart, the next
  second is looked at from there and the inputs lead back to the planned way, with the same orbs and portals. A death
  the simulation did not expect makes that place deadly for all plays, and the inputs before it change. If nothing gets
  through, the search runs once more with those places. The flights that went differently are saved in the report.
* **Locked controls** - where the level switches the controls off (Options trigger), the scan records it, and no play
  clicks there.
* **Click limit** - 15 clicks per second kept up; two or three may come faster, as in a double click. The limit is
  a setting.
* **Difficulty**, **Gameplay** - see below.
* **Zones**, **ZoneEdit** - no-go areas as polygons, and the tools that draw them. Polygons are joined and cut with
  [Clipper2](https://github.com/AngusJohnson/Clipper2) (Boost licence, in `src/core/clipper2`).
* **Song** - finds the notes in the level's song, for the sync mark.

`src/mod` is the Geode side: scanning, replaying, the window.

### Why no way is missed

`src/core/Reach.cpp` decides whether there is a way. Think of a graph: a state is everything the next steps depend on, and
every state has two edges, button down and button up. The search goes through this graph and only ever drops

* states in which the player is dead, and
* states that were there before, equal bit for bit (or equal and with a finger that has rested at least as long).

It never drops a state for being *similar* to another one. Similar states are put off: a grid over height and speed is refined
over seven levels, and a state waits on the first level whose cell is still empty. New places far ahead go first, finer
differences and places further back later. Each waiting state has a cost and only finitely many are cheaper, so its turn
comes, however long the part is. That makes the usual case fast without ruling anything out.

There are three ways to end: a way was found, which is the exact result of its inputs from the start; there is none,
because nothing is left to try; or the user stopped it. There is no
limit on time, length or states. When memory runs out, states are worked out again from their inputs instead of being given up.

What this does not promise: a hard part without a way can keep the search going for longer than anybody waits, since
proving it takes trying everything that differs; then it says how far it has come. It holds for the physics it is given, which in the
mod are the game's own, and for clicks up to the chosen limit on steps of 1/240 s. Equal states are recognised by 64 bits, so a mix-up is
possible in theory. And it is about one way: the **list of types** comes from the merging search, starts from the way that was found
and says when it is not complete.

In the mod nothing of this rests on the simulation in `Sim.cpp`: every step is one of the game, and two states only count as equal if
everything the game keeps about the play is. The simulation is for tests without the game.

`tests/reach.cpp` compares it with trying every input there is on 400 short parts, and with parts built around one
narrow way, also with very little memory.

## The rating

10 is what an average person passes in half of the attempts, 19 an average gamer. The scale is
proportional to timing precision, so 20 needs errors half as large as 10.

Everything is one formula of continuous quantities. Nothing in a level adds or removes points because a
condition is met; events are only counted as terms of the sums. With skill `s` (1 = average person), the chance to pass is

    P(s) = product over inputs of  erf(w / (2 sqrt2 sigma)) * (1 - n e)          rating = 10 s  where P(s) = 50 %
    sigma = (0.11 / s) * sqrt(D^2 + M^2) * F * N * B
    e / (1 - e) = 0.0256 / s * exp(I)

| Symbol | Formula | Source | What is still assumed |
| --- | --- | --- | --- |
| w | timing window, measured in the simulator | | |
| D cues | 1/D² = 1/P² + 1/V² | Lee & Oulasvirta, CHI 2016 (tested on Flappy Bird); Lee et al., CHI 2018; Intermittent Click Planning, arXiv 1806.02973 | that their numbers hold for practised Geometry Dash play |
| P rhythm | gap * (1 + sin²(pi log2(gap / gap before))) | the cue model; regular, doubled and halved gaps can be foreseen | the shape and strength |
| V view | V(t) = 1/(e^(22.8 t) - 1) + 0.40; after portals V² = V(screen)² + sum of (1 - e^-d) (V(t since)² - V(screen)²) | the cue model | the mixing |
| M finger | 0.777 * level(0.3 s / T) * rise(rate / 7.1 Hz) | percussionists' 16 / 10 / 12 ms at 1000 / 500 / 300 ms, Fujii et al. 2011 in Repp & Su 2013; 7.1 Hz fastest tapping, PMC6008331 | below 300 ms and above 7.1 Hz |
| F fatigue | 0.82^(-load), load = sum over earlier clicks of e^(-t / 30 s), 1 after 30 s at 7.1 Hz | 18 % loss after 30 s of fastest tapping, PMC6008331 | the recovery time |
| N nerves | e^(0.002 t) | form from NaN GD, size fitted, see below | that it holds for easier levels |
| B two icons | 1 + 0.49 (1 - e^-d) | 1.49 times the spread with a second task, PMC12550904 | that icons moving alike are one task |
| 0.0256 | odds of a 2.5 % mistake rate | Wichmann & Hill 2001 (0-5 % for trained observers) | the value inside that range, and that it shrinks with skill |
| I information | -ln(1 - trap) - ln((1 + familiar) / 2) | log odds add up information | that both parts count fully |
| trap | share of the ways of playing that still look fine here but are lost | measured in the search | |
| familiar | weighted mean of e^-d to a plain jump and all earlier inputs | e^-distance: Shepard 1987; weights 0.21 * 0.59^k + 0.02 * 0.992^k: Smith et al. 2006, PMC1463025 | weight 1 for the plain jump |
| n | 1 for a press, e^(-w / 0.1 s) for a release, which also happens by itself | | the 0.1 s |

`level(x) = x / (1 + x^8)^(1/8)` and `rise(x) = (1 + x^8)^(1/8)` are a rise that levels off and one that sets in at 1.

`d` is the mean distance, in blocks, between the paths the icon draws within 0.25 s around two inputs (for a portal, the
way before against the way after; for a dual, one icon against the other). So orbs, turned gravity, a reversed direction or
another mode need no entries of their own: they count by how differently the icon moves, and less once they repeat.
That orbs and gravity changes matter at all agrees with Starmeter (limpy183-dev, 8451 levels), where they are among the strongest
predictors of star ratings. The size of the effect has not been fitted.

The parts shown under the graph are Shapley values: what each part adds, averaged over every order of adding them. They
sum to the rating. The curve is the same formula with each input weighted by a normal curve of 0.35 s around the moment.

Next to the rating stands the 24 h precision of NaN GD, https://nandl.pages.dev.

### Checked against community data

The precision formula was rebuilt from NaN GD's description and gives his published values for 15 extreme
demons to within about 20 %, mostly 5 % (inputs were spread evenly, since only the counts of 1-7 frame windows are
published). Rank correlation with the community's order of these levels: NaN GD's published precision 0.92,
this rating's formula 0.90 with lapses and 0.81 without. With 15 levels these are rough numbers, and they
say nothing about easy levels.

### Nerves

Precision falls with the time survived as in NaN GD's formula, exp(-k t). He did not publish k but how he set it:
Flamewall has to land between Thinking Space II and Amethyst. With the real lengths (406, 70 and 102 s) that gives
k = 0.0014-0.0016 per second for the 24 h precision and 0.002-0.0026 for this rating. Independently, the order of the 15 demons
is matched best around 0.0015 (24 h precision, correlation 0.92 -> 0.96) and 0.0015-0.003 (this rating, 0.90 -> 0.92).
The default is 0.002, a loss of 11 % per minute; it is a setting. Resampling the 15 levels moves the best value between
0 and 0.006, so it is an estimate, and it comes from extreme demons only.

## The gameplay marks

*Gameplay* above the graph shows how well the selected type of play is made, one mark per element. 10 is the best
that can be reached. Tap a mark to see it over the part. The marks stand apart from the difficulty: hard is not bad.

Nothing is added or taken off for a condition that is met. Each mark is 10 times the mean, over all clicks, of a formula
between 0 and 1. Most are chances: that a player with ordinary eyes and hands sees it, reaches it or survives it.
Counts only appear as variables, such as clicks per second. No formula looks at the name of a game mode; what the button
does in a mode comes out of the simulation.

Φ is the normal distribution, G(x) = 1 - exp(-x²), W the timing window of a click, a the gap before it.

| Mark | Formula for one click | Variables |
| --- | --- | --- |
| Sync | (p - p₀) / (1 - p₀), p = exp(-d² / 2s²) | d: time to the nearest note after bending the click up to 50 ms inside W; p₀: mean p of a random click in the 4 s around; s = 40 ms |
| Flow | rhythm · letting go\* · Φ((r - 70 ms) / 15 ms) | h: longest hold that still works; r: longest rest before the click |
| rhythm | 1 - b · k · (1 - max over p:q of (pq)^-¼ · exp(-(log₂(a/a') - log₂(p/q))² / 2σ²)) | a': the gap before a; k = exp(-(a² + a'²) / 2(1.8 s)²); σ² = 0.1² + (W / √12 a ln 2)²; b: 1 - effect of letting go |
| Control | (1 - blind) · (1 - broken) · (1 - debt) | |
| blind | Φ((250 ms - (T - ℓ)) / 80 ms) · (1 - (1 - H)(1 - G(δ / ½c))) | T: time to the next click; ℓ: time until the icon really goes where the click pushes it; H: entropy in bits of "up or down" among the clicks around; δ: how far a slip of 30 ms leads off by the next click; c: free space |
| broken | exp(-(c / 150)²) · (1 - G(W / (¼ c / v))) | c / v: the timing the gap suggests; v: speed |
| debt | chance that a slip of N(0, 30 ms) which lives now cannot be saved by the next click | |
| Readability | G(seen / ½ s) · min(1 - lost · (1 - G(t / ½ s))) / (1 + 0.49 G(u / 15)) | seen: see below; t: time since a portal (lost = 1) or a leap of L units (lost = G((L / 45)²)); u: units by which the second icon leaves the mirror image or copy of the first |
| seen | min over what the click depends on of ∫ in · √opacity · icon · exp(-(m / 30)²) dt, up to the last moment at which the click still works | in: share of the obstacle inside the camera; icon: whether the player is shown; m: units by which it misses its later place if it goes on moving as it does now |
| Fairness | (1 - chance of a slip that dies although a bigger one lives) · (1 - share of ways already lost) | slips N(0, 30 ms) |
| Balance | exp(-abs(ln(D / median D))), weighted by D | D: difficulty at the click |
| Variety | 1 / (1 + Σ exp(-½ dist² - Δt / 10 s)) over earlier clicks | dist: difference in gap and hold (half octaves) and in the way moved (blocks), for the click and the one before |
| busy | G(m / 1.2) | m: moves per second. A press or release counts by its effect, G(e / 3), e: units the path changes if it comes 30 ms late |
| Fun | 1 - √(mean of (1 - x)²) over the marks above and busy | distance from the ideal point, so one big flaw counts more than several small ones |

\* 1 - effect of letting go · (1 - Φ((h - 90 ms) / 20 ms)), so holds only matter where they do something.

From publications: 102 ms for a noticeable offset (PLoS ONE 9(2) e87176), 1.8 s as the longest rhythm (Repp & Su 2013),
70 ms as half a cycle of the fastest tapping (PMC6008331), 1.49 for a second task (PMC12550904), and the shape of Variety
(diversity with similarities, Leinster & Cobbold 2012). 250 ms is a common value for a simple reaction. **All other numbers
are assumed.** Decoration, bugs, the wrong gravity after a dual and what other levels do are not measured.

### What is on the screen

A click depends on the place where it is made, on the orb it uses, and on the obstacles that end the play when it comes
just too early or just too late. The simulation finds them. A later click that could still save the play takes them out
again, as far as it does anything. For each, *seen* adds up how long and how clearly it was shown beforehand. A release
is treated the same way, by its effect. So an obstacle that is switched on, fades in, jumps in or enters the camera
shortly before the click lowers the mark smoothly. One that comes steadily towards its place does not.

The camera (position, zoom, rotation) and the opacity of the objects are recorded during the scan. If a play is higher
or lower than the scan flight, the picture is moved with it to keep the icon 90 units from the edge. Many levels hide the
obstacles and draw decoration in their place, so for each obstacle 1 - Π(1 - fit · opacity) over the objects drawn there
counts, with fit = shared area / √(area · area). One course from `tests/gameplay.cpp`, spikes shown some time before
they are reached (the click itself comes up to 0.27 s earlier):

| | 1.2 s | 0.8 s | 0.5 s | 0.3 s | 0.1 s |
| --- | --- | --- | --- | --- | --- |
| Switched on: Readability | 9.8 | 8.7 | 5.0 | 1.7 | 0.0 |
| Faded in: Readability | 9.8 | 9.5 | 7.3 | 4.2 | 1.1 |

Not seen by this: obstacles covered by decoration in front of them, colours too close to the background, flashes and
shaders, and what fades only because the player set off a trigger.

### Why some gamemodes are disliked

| Mode | Reason given by players | Where it shows |
| --- | --- | --- |
| Swing | "confusing delay on every click"; the guide calls it the least responsive mode, best in big arcs | blind |
| UFO | "the timing is annoying", spam clicking | broken, blind |
| Spider | parts "feel the same"; teleports are confusing | Variety, Readability |
| Robot | micro clicks | Flow |
| Wave | spam, hard changes in and out | blind, Readability |
| Ship | floating along with nothing to do | busy |
| Cube, ball | a fixed path can bore | Variety |
| Dual | not symmetrical, two things to watch | Readability |

The swing divides players because its delay is good or bad depending on the part. After a click it drifts on the old way,
and as each click turns the pull around, the button means "up" one time and "down" the next (H = 1; 0 for ship, UFO and
wave). In a big arc the player sees the turn long before the next click, and the delay is what bends the arc. In a
straight corridor the next click is due before the last one shows. `tests/gameplay.cpp` compares such pairs:

| | Good | Bad |
| --- | --- | --- |
| Swing, big arcs / straight corridor of 2.5 blocks: Control | 10.0 | 0.7 |
| The same corridor, ship / swing: Control | 7.4 | 0.7 |
| UFO, gates that fit the hop / one block off: Control | 9.8 | 5.3 |
| Spider, time to look / at once: Readability | 9.8 | 4.1 |
| Robot, free hops / micro clicks: Flow | 9.6 | 0.1 |
| Dual, mirrored / different modes: Readability | 9.9 | 6.6 |

Sources: GD Creator School, [Using Gamemodes](https://www.gdcreatorschool.com/docs/guides/gameplay-1/using-gamemodes/),
[Making Duals](https://www.gdcreatorschool.com/docs/guides/gameplay-1/making-duals/),
[Making Sync](https://www.gdcreatorschool.com/docs/guides/gameplay-1/making-sync/),
[Click Patterns](https://www.gdcreatorschool.com/docs/guides/gameplay-1/making-click-patterns/),
[Pacing](https://www.gdcreatorschool.com/docs/guides/gameplay-2/pacing-1-basics/),
[Fairness](https://www.gdcreatorschool.com/docs/guides/gameplay-2/pacing-3-fairness/); a Korean
[layout course](https://gall.dcinside.com/mgallery/board/view/?id=geometrydash&no=30427); Steam discussions
[1](https://steamcommunity.com/app/322170/discussions/0/3423312514201719716/),
[2](https://steamcommunity.com/app/322170/discussions/0/563659290304454573/),
[3](https://steamcommunity.com/app/322170/discussions/0/761806262586563283/). The discussions are opinions of few people, and
every one of these modes also has defenders there.

### What is known about fun

* 9,951 demons on GDDL have an enjoyment vote (list saved by Starmeter): mean 6.8 of 10, standard deviation 1.1.
  Their tier explains 0.2 % of the differences, so difficulty is not part of the mark.
* Levels of the same creator resemble each other (intraclass correlation 0.33), those with the same song less (0.16).
  So the making of a level matters, but also looks and music, which are not measured here.
* In a study of Mario levels the number of enemies went best with enjoyment (rank correlation 0.42), which is why having
  little to do lowers the mark. Two people agree only to 0.45 on enjoyment, against 0.80 on difficulty (Summerville et al. 2017).

The mark for fun has **not** been compared with votes yet: that takes these marks for levels that have votes. Every
analysis adds a line to `gameplay.csv` in the mod's save folder; with a few dozen demons in it the weights can be fitted
to GDDL's enjoyment. Until then use it to compare versions of a part, not as a predicted vote.

## The overall rating

*Overall*, the first row of the list, rates all types together: difficulty, every gameplay mark and both graphs. Tap a type
to see it alone. The box in front of a type decides whether it takes part; all of them do at first, and the box of the
first row switches all at once.

The plain mean of the types would be wrong. Many of them differ by a hair, and nobody takes the one that is far harder
than the rest, or one that nobody sees. So a type counts by the chance that a player ends up with it. **The easy way is the
rule.** A harder one is only taken if the easy one is hard to find, or if both are about equally hard. These are two
questions, and each has reasons of its own.

**Does the player find the way?** One try shows a way with the chance *seen*, the product of

| | Factor | Based on |
| --- | --- | --- |
| It is easy to miss | whether the least visible click of this way was seen coming (as in Readability) | |
| It leaves out an orb, pad or portal that other ways use | 1 - 0.5 · seen · exp(-(distance / 2 blocks)²) | objects lead players; the size is assumed |
| It leaves the structures (flying modes) | 0.8 per second with nothing above or nothing below for a screen | assumed |

A slip on one way shows another one next to it: at least 0.003^(1 - s · exp(-d)) with *s* of the other way and *d* the blocks
between them where they are furthest apart. *seen* is taken against the clearest way that works at least once in some 100 tries. After n
tries 1 - 1 / (1 - n · ln(1 - seen)) of the players know the way: people differ in what they notice, so some take
long (a mixture of exponentials). n = 15 / p of the way the player is on (assumed), so whoever is stuck finds the others.
The share is the mean over all sets of known ways (choice sets, Manski 1977), as one integral, see `src/core/Overall.cpp`.

**Which of the known ways do they take?** Each in proportion to

    u_i · p_i^7 · m_i

| | Meaning | Based on |
| --- | --- | --- |
| p | chance to pass with this type, for a player who passes the part in half of the attempts (see the pass rate setting) | People [prefer the movement with the higher expected gain](https://www.psychologicalscience.org/journals/psychological-science/j.1467-9280.2006.01816.x/), close to the best choice, and more so [with feedback and long training](https://research.aston.ac.uk/en/publications/a-re-examination-of-probability-matching-and-rational-choice/). The exponent is not from there: it is the chance that a way did best in n tries of each, π / √6 · √n, with n = 30 (assumed). In the laboratory single choices between options that win 70 % and 30 % of the time are weaker, 1.6-2.2 ([1](https://pmc.ncbi.nlm.nih.gov/articles/PMC5776328), [2](https://doi.org/10.3758/s13421-012-0268-3)); here it is about the way a player settles on |
| m | what people like or dislike about a way that works as well as another one. **All of it together makes a way at most 3 times as likely as another**, as much as a difference of 17 % in p | between tasks with the same outcome 61-73 % of the choices go to the one that takes less effort ([PMC2970648](https://pmc.ncbi.nlm.nih.gov/articles/PMC2970648)), 1.6-2.7 to 1 |
| u | uniqueness of the path, 1 / sum_j exp(-d_ij) · min(1, weight_j / weight_i). Ten near copies count like one, and hard copies do not count against an easy way | path size in models of route choice (Ben-Akiva & Bierlaire 1999), without the ways nobody takes ([Duncan et al. 2020](https://eprints.whiterose.ac.uk/id/eprint/156992/)); likeness: Shepard 1987. d: mean distance between two paths, in blocks |

What goes into m:

| Reason | Factor | Based on |
| --- | --- | --- |
| Clicks off the beat | per click (0.85 + 0.15 · fit / fit of a random click), so clicks on a note make a way likelier | 15 % of the clicks are led by the music: assumed |
| Runs close to spikes | 0.8 per half second right next to them, fading with exp(-distance / half a block) | people pick the side with more room around an obstacle, even on a longer path ([PMC8316463](https://pmc.ncbi.nlm.nih.gov/articles/PMC8316463/)); the size is assumed |
| More clicks | 0.9 per click, 0.8 for one that does nothing | people prefer the movement that costs less effort ([PMC3704797](https://pmc.ncbi.nlm.nih.gov/articles/PMC3704797/)); the size is assumed |

Only moments at which the ways part count. The window shows for each type how many players take it and what holds it back
most. **No data on which ways players really take went into this.** The directions are plausible, the sizes are not
measured. Left out: ways known from videos of other players, and habits from other levels.

* **Difficulty**: the least skill at which sum(share · p) reaches the pass rate. A much harder extra way hardly changes
  it, an easier one lowers it.
* **Marks, curves and parts of the difficulty**: means weighted with the shares, so what a player meets on average.
* **Different ways**: exp(-sum(share_i · ln sum_j(share_j · exp(-d_ij)))), the diversity of the types (Leinster & Cobbold
  2012). 60 types that are nearly the same are worth about 1.

Only types that the search has listed can take part. A wall that is drawn but not solid looks like a wall to players and
not to the program: clear the box of a way through it.

## The game's physics

`src/mod/Physics.cpp` does not imitate the game: it calls it. For every step that the search tries, a real player is
set to the state it goes on from, the game's own functions run in the order in which `GJBaseGameLayer::update` calls
them (`handleButton`, `updateInternalActions`, `PlayerObject::update`, `checkCollisions`, `updateRotation` and so on),
and the result is stored: whether the player lives, and every member of the player.

* The level is played by the game, too. How it goes on (moved and switched objects, camera, time) is recorded in a
  flight of the real game and shared by all plays that do the same to it. When a play touches a trigger, uses a trigger
  orb, picks something up, or passes a trigger at another step than in the recording, the game makes a flight of its own
  for it. Effects of triggers are never added up. The state at the point where it branches off is compared with what
  the search had.
* Such a flight starts at a checkpoint of the game shortly before that point, and at first goes on for one second only,
  as most ways end soon (`src/mod/Mark.cpp`). A checkpoint does not carry everything, so the rest is stored next to it.
  The steps between the checkpoint and the branch have to come out bit for bit as they were recorded, or the flight is
  made from the start of the part instead. The first few and every sixteenth are flown from the start as well and
  compared up to their end; if one is different, the search starts over without checkpoints.
* What moves with the player is somewhere else in every play, so the game's functions move it in every single one: groups
  that follow the player's height, at once or later (trigger 1814), and groups that are locked to the player (move
  trigger). A move trigger that aims at the player gets a flight of its own for every place it can go off at.
* The report file says how long a step takes, and what of it.
* Before the search, two recorded flights are flown again this way and compared with the recording step by step, bit for
  bit. If a single step comes out differently, nothing is searched, and the report file says where and in what.
* While steps are only tried, everything else the game would do is held back: deaths, sounds, effects, items, triggers.

The simulation in `src/core/Sim.cpp` decides nothing any more. It fills in what the game does not show but the search
uses to tell states and types apart, and it stands in for the game in `tests/`.

## Limits

* Triggers that keep an eye on the player (rotation or area effects around the player, dynamic moves) or on the height of
  the camera move objects differently in every play, and here as in the scan. Plays found there are still flown in the game before they
  are listed, but some ways may be missing; the window says so.
* With 2.2081 on Windows, random triggers go the same way in every flight of the mod, but not in an attempt of yours.
  With 2.2091 they are not held still.
* The more triggers can be set off at different moments, the more flights are needed. After 2000 the rest is left out, and
  the window says so.
* Not simulated: platformer mode, rotated gameplay or reversing set off by other triggers, triggers used
  more than once, more than 8 triggers in one play. The window names what it finds.
* In the simulation, slopes are approximate. Plays that the game disagrees with are repaired or left out.

## Build

Push to GitHub and take the `.geode` file for your version of the game from the run's artifacts:

| Game | Geode | Artifact |
|---|---|---|
| 2.2091 | 6.1.0 | `playtester-gd-2.2091` |
| 2.2081 | 5.11.2 | `playtester-gd-2.2081` |

A mod file only loads in the version of the game it was built for. `mod.json` is set up for 2.2091; to build
for 2.2081 with the Geode CLI, change `geode` and `gd.win` in it as the workflow does.
Copy it to `Geometry Dash/geode/mods`.

## Credits

24 h precision: NaN GD (https://nandl.pages.dev). Physics values and rules were learned from
camila314/gd-sim and eoq2/pathfinder, and the rules for slopes, turned boxes, dual, portals, teleports, saws
and click timing from b1nt1n/PathWeaver (MIT License, Copyright (c) 2026 The gdsolver Authors); all written
anew here. That a player can be stored and put back exactly, and what belongs to it, was learned from PathWeaver, too.
