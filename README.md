<img src="logo.png" width="96" align="right">

# Genie

A Geometry Dash macro bot whose Pathfinder finds the route by itself. What it can do is in [about.md](about.md), what changed in [changelog.md](changelog.md).

**Needs** Windows and Geometry Dash 2.2091 with [Geode](https://geode-sdk.org) 6.2.1, or Geometry Dash 2.2081 with Geode 5.11.2. Each has its own file.

## Install

Put `genie.bot.geode` from the release into `geode/mods` in your Geometry Dash folder. Open the menu in the game with **F8**.

Updating is the same, just replace the file. The dev alphas have higher numbers, but they are older.

## Build

With the Geode SDK installed, `GEODE_SDK` set, and clang-cl:

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl
cmake --build build
```

That is for 2.2091. For 2.2081 put `"geode": "5.11.2"` and `"win": "2.2081"` into `mod.json` and use that SDK, the source is the same (`src/compat.hpp`).

`tests/core_test.cpp` tests the simulation and the solver without the game. `-DGENIE_SELFTEST=ON` builds a version that plays a level by itself, see the top of `tests/ingame_test.cpp`.

## Benchmark

`tests/benchmark/` holds two levels with 100 very hard rooms, and `tests/benchmark.py` made them. A macro that beats both in the real game exists, so every room is possible. `sim_check <tape> bench <score file>` tries each room alone with the same number of simulated ticks, so the score out of 100 does not depend on the PC. It moves a few points with the seed, compare more than one.
