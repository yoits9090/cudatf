# Building CUDA TF

The engine uses C11, POSIX threads, libm, liblzma 5.4+ and OpenSSL Crypto.
Python 3.9+ generates the Relay arena and runs the CLI tests. The engine has
no Python or CUDA runtime dependency.

## Dependencies

On Ubuntu 24.04, install the compiler and development packages.

```sh
sudo apt-get update
sudo apt-get install build-essential cmake liblzma-dev libssl-dev python3
```

On macOS, install the Xcode Command Line Tools and the Homebrew packages.

```sh
brew install cmake openssl@3 xz python
export CMAKE_PREFIX_PATH="$(brew --prefix openssl@3):$(brew --prefix xz)"
```

## Build and test

Run these commands from the repository root.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/cudatf --help
```

[Relay](../tools/relay.py) is a small synthetic field with two bases, 32 spawn
points and 124 walkable areas. CMake generates its collision and navigation
data in `build/relay`. Keep that directory alongside the build. The CLI
uses its configured absolute path. No game installation or downloads are
needed for the default tests.

## Use the library

To use an installed copy, build the [two-match example](../examples/embed).
It gives one match a 32-tick head start, copies it into a second slot, then
applies opposite movement commands for 16 ticks. Both clocks reach tick 48
at different player positions.

```sh
cmake --install build --prefix "$PWD/build/prefix"
cmake -S examples/embed -B build/embed -DCMAKE_PREFIX_PATH="$PWD/build/prefix"
cmake --build build/embed
./build/embed/branch build/relay
```

A downstream CMake project can link the exported target.

```cmake
find_package(cudatf 0.1 CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE cudatf::engine)
```

For a library-only build, configure with `-DCUDATF_DEMO=OFF -DBUILD_TESTING=OFF`.
This skips both Python discovery and arena generation.

The [batch API](../include/ctf/batch.h) uses a single owner per batch.
Keep the map open until the batch has been freed. Set the worker count
before enabling bots. Array entry `world * actors + actor` belongs to
one player. A zero in the active mask freezes the corresponding match.
A failed step leaves the last committed state intact.

## Optional local maps

Set `TF` to your own installation's `tf` directory containing `maps/`,
`tf2_misc_dir.vpk` and its archive chunks. The reader supports a subset of
BSP v20 and NAV v16.2 data. The optional integration tests expect a specific
version of `ctf_2fort` and can fail after a game update.

```sh
cmake -S . -B build-local -DCMAKE_BUILD_TYPE=Release -DCUDATF_TF="$TF"
cmake --build build-local --parallel
ctest --test-dir build-local --output-on-failure
./build-local/cudatf --tf "$TF" --map ctf_turbine --worlds 8 --ticks 40000
```

## Distribution

This repository contains the simulation core, C headers, tests, examples and
benchmark tooling. It links against system libraries. The demonstration GIF
is an excerpt of a separately rendered replay using local Team Fortress 2
content. The repository contains no game installation, map archives, models,
textures, renderer or trained weights. The [MIT license](../LICENSE) covers the
software and its documentation, excluding the [demo GIF](demo.gif).
See [Valve's video policy](https://store.steampowered.com/video_policy) for the replay.
