# Controls

The mod's hotkeys are pressed in the game window. They cannot be rebound.

## Hotkeys

- Play / Pause: `F5`
- Step one tick: `F6`
    - Held for more than half a second, it keeps stepping, 10 ticks a second. `step_repeat = (ticks per second)` in `mina-tas.cfg` changes the rate, and `0` turns the repeat off
- Restart: `F7`
    - Fast forwards to the last [breakpoint](commands.md#breakpoints) and pauses there, or plays from the top when there is none
- Show / Hide overlay: `F8`
- Start / End recording: `F9`
- Back to the start of the current room: `F10`
- Fast forward to the end: `F12`

A run that is held (on a `stop`, the end of the file, a failed `assert` or a refused command) does not resume with `F5`. Restart it, or edit the movie.

## Recording

Recording writes what you play into the movie as input lines.

1. Get the run held on the `stop` you want to record in front of, or at the end of the file. `F12` goes to the end.
2. Press `F9`. The recording starts paused, and the overlay says `paused, recording`.
3. Press `F5` to run it and play, or `F6` to record one tick at a time.
4. Press `F9` again to end the recording.

`F5` pauses a recording and runs it again, and `F6` while paused records one tick of whatever you are holding. A recording ended before any tick was recorded leaves the file as it was. To play slower than real time, set the rate from outside first with `tools/tasctl.py rate 0.25` (see [Socket protocol](protocol.md)).

A controller records as it is. The keyboard records as pad buttons:

- `W` `A` `S` `D` or the arrow keys = d-pad
- `Space` = `A`
- `K` = `B`
- `J` = `X`
- `L` = `Y`
- `[` `]` = `L1` `R1`
- `;` `'` = `L2` `R2`
- `Return` = `START`
- `E` = `SELECT`

To change the map, add `key.(KEY) = (BUTTON)` lines to `mina-tas.cfg` in the mod's folder. These put `A` on Z and `B` on X:

```
key.Z = A
key.X = B
```
