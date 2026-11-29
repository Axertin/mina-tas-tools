# Input file

A movie is a text file that the mod reads from top to bottom. Most lines are input lines:

```
(Ticks),(Buttons)
```

A line like `60,R,A` holds right (`R`) and `A` for 60 ticks. A tick is one fixed update of the game. There are 60 of them in a second, or 120 with a [`TickRate: 120`](#headers) header.

A number on its own, like `30`, holds nothing for that many ticks. A count of 0 is an error.

## How inputs are read

An input line says which buttons are held, not which are pressed. These two lines are one press of `A` held for two ticks, the same as `2,R,A`:

```
1,R,A
1,R,A
```

For two presses, let go in between:

```
1,R,A
1,R
1,R,A
```

## Available buttons

Names follow the Xbox layout.

- `U` `D` `L` `R` = d-pad
- `A` = bottom face button
- `B` = right face button
- `X` = left face button
- `Y` = top face button
- `L1` `L2` `L3` `R1` `R2` `R3` `START` `SELECT` `LSTICK` `RSTICK` = the game's own names
- `S` = left stick
    - Format: `S:(x):(y)`, each axis from -32768 to 32767
    - Example: `30,S:32767:0`
- `S2` = right stick, in the same format

The d-pad and face buttons also go by the game's long names, `DPAD_(direction)` and `BPAD_(direction)`, with `UP`, `DOWN`, `LEFT` or `RIGHT` as the direction. `LSTICK_(direction)` and `RSTICK_(direction)` are a stick pushed that way, as a button.

Button names, command names and header names can be written in upper or lower case.

## Headers

Headers go in the main file, as `Name: value`. A header the mod does not know is an error.

- `TickRate: (60 or 120)`: ticks per second, defaults to `60`. [`loadsave`](commands.md#loadsave) sets the game to it.
- `Seed: (number)`: seed of the game's random stream, defaults to `0`. `loadsave` applies it.
- `Revision: (number)`: the game revision the movie was written for. The movie is not loaded on any other revision. Leave it out to skip the check.

Numbers can be decimal or hex with `0x` (`Seed: 0x5EED1234`).

## Other lines

- Comments: everything from a `#` to the end of the line is ignored.
- [Labels](commands.md#labels): a name and a colon, like `bridge:`, names the line that follows.
- Breakpoints: a line of three stars (`***`). Play pauses there, and a restart fast forwards to the last one in the movie.
- [Commands](commands.md): load a save, wait for the game, check its state, pull in other files.

## Example

```
# Walks left out of the first room.
Revision: 149150
Seed: 0x5EED1234
TickRate: 120

loadsave new
wait 600
leave:
120,L
waitroom
assert room 3
***
stop
```

## Errors

A movie with errors is not played. Each error is reported as `(file):(line): (message)`, on the overlay and to anything connected to the socket. `tas-lint (movie)` in the mod's build directory checks a file without the game.
