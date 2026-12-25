# Playtester

A Geometry Dash (2.2091 or 2.2081, Windows) mod for Geode that helps creators playtest: it finds every type of
play through a part of a level, lets you watch each one, and rates how hard it is.

## Use

1. Play the level and pause where the part should start. Press **Playtest**, then **Set here** next to *Start*
   (this places a practice checkpoint). Without it, the part starts at the last checkpoint or the level start.
2. Type the end percentage, or pause there and press **Set here** next to *End*.
3. **Analyze.** The game flies through the part once to record moving objects, and once more for every trigger
   orb and touch trigger to see what it does. Then the search runs.
4. Pick a type on the left. **Play** shows it in the game; **Check all** runs every type through the
   game's own physics and marks the ones that really work.

## How it works

`src/core` has no game code and is tested on its own (`tests/`).

* **Sim** - player physics at 240 steps per second.
* **Search** - explores reachable states step by step and merges practically equal ones, removes states
  that cannot reach the end, and splits the rest into types: the same clicks on the same platforms and
  orbs, or the same route for ship, UFO, wave and swing. Timings of one type form one unbroken range.
  Plays that need more than 15 clicks per second (two presses less than 1/15 s apart) are left out;
  the limit is a setting. Every listed play is simulated again from start to end without merging.
* **Difficulty**, **Gameplay** - see below.
* **Song** - finds the notes in the level's song, for the sync mark.

`src/mod` is the Geode side: scanning, replaying, the window.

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

| Mark | 10 means | Lowered by | Idea from | Assumed |
| --- | --- | --- | --- | --- |
| Sync | every click on a note | clicks off the notes; 0 is what random clicks would get. Not shown without a song or when notes are everywhere | [Making Sync](https://www.gdcreatorschool.com/docs/guides/gameplay-1/making-sync/); musicians notice an offset of 102 ms on average (PLoS ONE 9(2) e87176) | 40 ms spread, notes of all strengths count the same |
| Flow | each click follows from the last | sudden changes of pace, odd gaps, holds without a rest, forced micro clicks | [Click Patterns](https://www.gdcreatorschool.com/docs/guides/gameplay-1/making-click-patterns/) | the limits: more than twice the pace, a rest of 70 ms, 0.1 s for a micro click |
| Control | the player steers | clicks that show late compared with the time left; gaps that look wide but do not fit the hop; slips that live now and kill later whatever comes next | [gamemodes](#why-some-gamemodes-are-disliked) | 0.1 s feels immediate, slips of 50 ms, half the timing the gap suggests is enough |
| Readability | as much time to look as at normal speed | high speed, clicks right after portals or a teleport, two icons that neither mirror each other nor move alike | [layout course, part 2](https://gall.dcinside.com/mgallery/board/view/?id=geometrydash&no=30427) (Korean) | the scale. Decoration cannot be judged |
| Fairness | a death is the player's fault | ways that look fine but are already lost; clicks where a slightly bigger slip lives and a smaller one dies | [Fairness](https://www.gdcreatorschool.com/docs/guides/gameplay-2/pacing-3-fairness/), [Pacing](https://www.gdcreatorschool.com/docs/guides/gameplay-2/pacing-1-basics/) | slips up to 50 ms |
| Balance | the same difficulty everywhere | choke points | [Pacing](https://www.gdcreatorschool.com/docs/guides/gameplay-2/pacing-1-basics/) | the formula |
| Variety | no pattern returns within 10 s | repetition | [Click Patterns](https://www.gdcreatorschool.com/docs/guides/gameplay-1/making-click-patterns/) | the 10 s. New compared with *other levels* is not measured |
| Fun | all of the above, and two clicks per second | anything above, and empty stretches | see below | equal weights |

### Why some gamemodes are disliked

No mark looks up whether a mode is popular. Players give reasons, and the reasons are measured, so a swing or spider
part that avoids them gets full marks and a cube part that has them does not. `tests/gameplay.cpp` checks such pairs.

| Mode | Reason given | Measured as |
| --- | --- | --- |
| Swing | "confusing delay on every click", used like a ship | Control: the way it keeps drifting against the room until the next click |
| UFO | "the timing is annoying", one wrong click and "you're just dead" | Control: the hop has one height, so a wide gap can have a narrow timing |
| Spider | parts "feel the same"; teleports are confusing | Variety: where clicks lead; Readability: time after a teleport |
| Robot | micro clicks | Flow: holds that must end within 0.1 s |
| Wave | spam, hard changes in and out | Flow, Readability |
| Ship | floating along with nothing to do | Fun: how busy the player is |
| Cube, ball | a fixed path can bore | Variety |
| Dual | not symmetrical, two things to watch | Readability: divided by 1.49, the timing spread with a second task (PMC12550904) |

Sources: GD Creator School, [Using Gamemodes](https://www.gdcreatorschool.com/docs/guides/gameplay-1/using-gamemodes/) and
[Making Duals](https://www.gdcreatorschool.com/docs/guides/gameplay-1/making-duals/); Steam discussions
[1](https://steamcommunity.com/app/322170/discussions/0/3423312514201719716/),
[2](https://steamcommunity.com/app/322170/discussions/0/563659290304454573/),
[3](https://steamcommunity.com/app/322170/discussions/0/761806262586563283/). These are opinions of few people, and every one
of these modes also has defenders there. Wrong gravity after a dual, a complaint as well, is not measured.

The marks also follow what the button does in each mode (assumed from the controls):

| | Holding | Letting go | So |
| --- | --- | --- | --- |
| Ship, wave | steers | steers | releases count as something to do, hold lengths as variety; no steady rhythm is asked. In the wave a release belongs on a note too; ship taps are not micro clicks |
| Robot | sets the height | ends the climb | releases count as something to do, hold lengths as variety |
| Swing | nothing | nothing | hold length is ignored; no steady rhythm is asked |
| UFO, ball, spider | nothing | nothing | hold length is ignored; clicks should form a rhythm |
| Cube | jumps again | nothing | long holds need a rest |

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

## Limits

* Not simulated: platformer mode, rotated gameplay or reversing set off by other triggers, triggers used
  more than once, more than 8 triggers in one play. The window names what it finds.
* What a trigger orb or touch trigger does is recorded with the plain scan as background; triggers that depend on
  each other are combined by adding up their effects.
* Slopes are approximate. Use *Check all* to see where the game disagrees.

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
camila314/gd-sim and eoq2/pathfinder (written anew here, not copied). They are not yet verified in the game.
