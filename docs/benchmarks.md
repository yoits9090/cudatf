# Running 1,024 matches

![Relay results by seed and a histogram of simulated match lengths](benchmark.png)

Each square shows the winner of one 16v16 match. Read left to right, then
top to bottom, from seed 1000 through 2023. The histogram groups finishes
into five-second intervals of simulated time. The clock under the title
measures elapsed time on the host.

## Reproduce the run

[Build the Release configuration](build.md#build-and-test), then run the
benchmark from the repository root. Relay uses the generated arena.

```sh
python3 tools/benchmark.py --workers 8 --runs 5 --output build/results.json
python3 tools/verify.py build/results.json
```

With a [local installation](build.md#optional-local-maps), add `--tf "$TF"`
to the first command to measure Turbine as well. The driver checks the
per-match scorecards and observation digests before writing a report.
It rejects repetitions that disagree.

To compare the full batch against one worker with a different dispatch
interval, use the same build and map.

```sh
./build/cudatf --worlds 1024 --bots 32 --workers 1 --ticks 40000 \
  --seed 1000 --stride 127 --json > build/serial.json
python3 tools/verify.py build/results.json build/serial.json
```

## What the clock measures

All 1,024 matches are resident in one process. Each match has its own clock,
random state, players, bot memory and flags. Workers share the collision data
and navigation graph. Each team fields eight Scouts and eight Engineers.
Scripted bots choose commands every 15 ms of game time.

A worker advances one match by up to 64 ticks before taking another.
A match freezes at three captures. Any match still running at tick 40,000
counts as unfinished. A world tick advances one match by one tick, regardless
of player count. Throughput divides the actual sum of world ticks by median
elapsed simulation time.

Timing starts after loading the map, setting up the worker pool and seeding
every match. It includes bot decisions, physics, combat, objectives and worker
synchronization. Final observation reads, validation, hashing, printing and
rendering are outside the timer. The [README replay](../README.md) comes from
a separate recording of the Turbine simulation, cropped and played at 2× speed.

## Reference run

The [raw report](../benchmarks/m5.json) uses [engine revision 28421a8](https://github.com/yoits9090/cudatf/tree/28421a84840d3b84bf045c42094ccec4de0d686b)
on an Apple M5 with 32 GB of memory, macOS 26.5.1 arm64, Apple Clang 17,
CMake 4.4.2 and the Release configuration. The engine uses `-O3` with
fast math and floating-point contraction disabled.

| Map | World ticks | Captures | Unfinished | Median | Range | Peak RSS¹ |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Relay | 3,280,599 | 4,598 | 0 | 1.809 s | 1.790–1.986 s | 35.1 MiB |
| Turbine | 10,324,849 | 5,092 | 0 | 9.788 s | 9.433–10.001 s | 60.0 MiB |

¹ Peak resident memory comes from a separate run of the same eight-worker
command under `/usr/bin/time -l` on macOS. The value covers the entire process.

The harness compares the first 256 ticks on one and eight workers, then runs
five full batches on eight workers. A separate full run on one worker with
stride 127 reproduced every match row and the final observation digest on
both maps. Results can differ between platforms. For example, the Ubuntu
and macOS CI jobs both finished all matches but recorded different tick totals.

Each `matches` row contains `[final_tick, red_score, blue_score, kills]`.
The row index plus the base seed gives the match seed. `map_sha256` covers
the BSP file. `observations_sha256` covers the native bytes of the final
actor observations. Internal bot state and navigation data are outside those
digests.

To regenerate the chart with Pillow 10+ and Arial or DejaVu Sans installed,
run `python3 tools/plot.py benchmarks/m5.json --output build/benchmark.png`.
