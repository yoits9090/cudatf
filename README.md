# CUDA TF

A C11 simulator for Team Fortress 2 capture the flag. It runs 1,024 independent
16v16 matches in one CPU process, with 32,768 bots in play.

![A wall of 1,024 matches zooms in on game 666 and pulls back out](docs/demo.gif)

*Each tile is a different match. The engine runs headless. This replay was rendered offline.*

## What works

- Fixed 15 ms ticks, map collision, movement, combat, respawns and flag captures
- Scripted Scout and Engineer bots with navigation, pistols and melee combat
- A [C API](include/ctf/batch.h) to step, pause, reset or [fork a live match](examples/embed/branch.c)
- An original test arena called Relay that builds without any game files

## Quick start

Requires macOS or Linux, a C11 compiler, CMake 3.24+, Python 3.9+, OpenSSL and liblzma 5.4+.
[Install dependencies](docs/build.md) or [embed the library](docs/build.md#use-the-library).

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/cudatf --worlds 1024 --bots 32 --workers 8 --ticks 40000
```

## Benchmarks

All 1,024 matches finished on each map. Times are the median of five runs on
an Apple M5 with eight CPU workers. Timing covers simulation only.

| Map | Time | World ticks/s | Red wins | Blue wins |
| --- | ---: | ---: | ---: | ---: |
| Relay | 1.81 s | 1,813,926 | 482 | 542 |
| Turbine (local game files) | 9.79 s | 1,054,848 | 643 | 381 |

[Reproduce the benchmark](docs/benchmarks.md) · [Per-match results](benchmarks/m5.json)

The current build uses simplified rules and weapons. It runs without CUDA,
a game client or a GPU.

## License

[MIT](LICENSE). The [demo GIF](docs/demo.gif) contains Valve game content and
is excluded from the software license. See [Valve's video policy](https://store.steampowered.com/video_policy).
