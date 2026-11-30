# mina-tas

TAS tools for Mina the Hollower, inspired by [CelesteTAS](https://github.com/EverestAPI/CelesteTAS-EverestInterop).

A movie is a text file of inputs and commands. The mod plays it into the game one tick at a time and reloads it when you save it. There are no savestates, so going back means a restart and a fast forward.

It works on game revision 149150, on Linux and on Windows. On any other revision `loadsave` is refused and the overlay does not redraw while the run is stopped.

## Quick start

The game has to be on Steam's `experimental-modding` branch, and Steam has to be running. Without both, the game's mod loader stays off and says nothing about it.

1. Download the mod from the [latest release](https://github.com/Axertin/mina-tas-engine/releases/latest) and unzip it, or [build it](#building).
2. Copy the `mina-tas` folder into the game's mods folder. Keep other mods out of it.
    - Linux: `~/.local/share/Yacht Club Games/Mina the Hollower/mods`
    - Windows: `%APPDATA%\Yacht Club Games\Mina the Hollower\mods`
3. Start the game with `-mod -mod-allow-code`.

The folder comes with an `example.tas` and a `mina-tas.cfg` that points at it, so the first launch plays the example: it starts a new game, skips the intro and stops when you have control. F5 plays and pauses, F6 steps one tick and F7 restarts. The rest are under [Controls](docs/controls.md).

To play your own movie, change the `movie` line in `mina-tas.cfg`. A relative path is relative to the mod's folder.

```
movie = example.tas
```

> [!IMPORTANT]
> The mod turns save writing off while it is loaded. Back up your saves anyway.

Where to go from here:

- [Input file](docs/input-file.md): how a movie is written
- [Commands](docs/commands.md): everything a movie can do besides hold buttons
- [Controls](docs/controls.md): the hotkeys, and recording inputs by playing
- [VS Code extension](editor/vscode/README.md): highlighting, breakpoints and stepping from the editor
- [Socket protocol](docs/protocol.md): for writing your own tools

## Writing a movie

```
loadsave new
wait 120
60,R,A
***
stop
```

Open the file in any text editor and leave the game running. Each time you save, the mod reloads the file. If the change is ahead of the run, the run plays into it. If it is behind, the run restarts, fast forwards to where it was and pauses.

Start every movie with `loadsave`. Restarting and going back do not work without it.

## Building

```sh
cd mod
cmake --preset clang-x64-debug && cmake --build --preset clang-x64-debug   # Linux, mod.so
cmake --preset msvc-x64-release && cmake --build --preset msvc-x64-release # Windows, mod.dll, from a Visual Studio developer prompt
cmake --preset mingw-x64-debug && cmake --build --preset mingw-x64-debug   # mod.dll cross-compiled from Linux
cd .. && cargo build --release                                            # the debug adapter
```

The folder to install is `mod/build/<preset>/mods/mina-tas/`.

`ctest --test-dir mod/build/clang-x64-debug` runs the mod's tests and `cargo test` runs the adapter's. `./format.sh` formats the C and C++ sources.

## What is where

```
mod/        the game mod, C++ and CMake
client/     mina-tas-dap, a debug adapter in Rust
editor/     the VS Code extension that uses it
docs/       input file, commands, controls and socket protocol
tools/      tasctl.py, a command-line client for the mod's socket
```
