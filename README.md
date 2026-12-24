# Playtester

A Geometry Dash (2.2091, Windows) mod for Geode that helps creators playtest: it finds every type of
play through a part of a level, lets you watch each one, and rates how hard it is.

## Use

1. Play the level and pause where the part should start. Press **Playtest**, then **Set here** next to *Start*
   (this places a practice checkpoint). Without it, the part starts at the last checkpoint or the level start.
2. Type the end percentage, or pause there and press **Set here** next to *End*.
3. **Analyze.** The game flies through the part once to record moving objects, then the search runs.
4. Pick a type on the left. **Play** shows it in the game; **Check all** runs every type through the
   game's own physics and marks the ones that really work.

## How it works

`src/core` has no game code and is tested on its own (`tests/`).

* **Sim** - player physics at 240 steps per second.
* **Search** - explores reachable states step by step and merges practically equal ones, removes states
  that cannot reach the end, and splits the rest into types: the same clicks on the same platforms and
  orbs, or the same route for ship, UFO, wave and swing. Timings of one type form one unbroken range.
  Every listed play is simulated again from start to end without merging.
* **Difficulty** - the rating is the precision (1 / standard deviation of the timing error, per second)
  a player needs to pass the part in half of the attempts. On top of the timing windows it counts plain
  mistakes per input, click speed, uneven rhythm, reading, traps (ways that look fine but are already
  lost) and endurance. The weights are in `Difficulty.hpp`; they are estimates, not fitted to data.

`src/mod` is the Geode side: scanning, replaying, the window.

## Limits

* Not simulated: platformer mode, rotated gameplay, reversing, trigger orbs, force blocks, objects moved by
  the player's own actions (touch triggers). The window names the ones it finds.
* Slopes are approximate. Use *Check all* to see where the game disagrees.

## Build

Push to GitHub and take the `.geode` file from the run's artifacts, or build with the Geode CLI.
Copy it to `Geometry Dash/geode/mods`.

## Credits

Precision model: NaN GD (https://nandl.pages.dev). Physics values and rules were learned from
camila314/gd-sim and eoq2/pathfinder (written anew here, not copied). They are not yet verified in the game.
