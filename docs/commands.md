# Commands

Commands go on their own lines between the inputs of a [movie](input-file.md). A command is a name followed by its arguments, separated by spaces.

Numbers can be decimal or hex with `0x`. Paths are relative to the file they are written in and cannot contain spaces.

When a command cannot do what it says, the run holds on that line and the overlay shows why. A held run does not resume with F5. Fix the movie and save it, or restart.

### `loadsave`
**Format:** `loadsave new` or `loadsave (path)`  
**Example:** `loadsave saves/hub.ycsave`

Starts the game from a save. `new` is the new-game save that comes with the mod, and a path names a `.ycsave` file. It also sets the game's tick rate and random seed from the movie's [`TickRate` and `Seed` headers](input-file.md#headers).

Put it first in every movie. Restarting, stepping back and reloading an edit behind the run all replay the movie from the top, and they are refused when it does not begin with `loadsave`.

Nothing else sets the tick rate. A movie without `loadsave` holds on its first tick unless the game already runs at the movie's `TickRate`.

### `writesave`
**Format:** `writesave (path)`  
**Example:** `writesave saves/hub.ycsave`

Writes the game's current save to a file, for a later `loadsave`.

### `gotostate`
**Format:** `gotostate (name)`  
**Example:** `gotostate GAMESTATE_HUB`

Moves the game to a gamestate, by the game's own name for it.

### `seed`
**Format:** `seed (number)`  
**Example:** `seed 0x5EED1234`

Seeds the game's random stream at this point in the movie.

### `wait`
**Format:** `wait (ticks)`  
**Example:** `wait 120`

Holds nothing for that many ticks. It is the same as an input line with no buttons.

### `waitroom`
**Format:** `waitroom`  
**Example:**
```
120,L
waitroom
```

Waits until the game has finished arriving in a different room.

`waitroom`, `waitcontrol` and `waitstate` take as many ticks as the game needs and report the count when they end. Each gives up after 3600 ticks and holds the run with `wait timeout`.

### `waitcontrol`
**Format:** `waitcontrol`

Waits until the player is in control.

> [!NOTE]
> The mod reads this from a timer in the player that it has to see working first. `waitcontrol` is refused until the player has been in control for 30 movie ticks in a row at some point since the game started.

### `waitstate`
**Format:** `waitstate (state)`  
**Examples:**
- `waitstate ready`
- `waitstate charged swing`
- `waitstate 255`

Waits until the player is in a state. The state is a number or one of these names:

- `ready` = 250
- `spin ready` = 251
- `charging` = 252
- `roll` = 253
- `smack` = 254
- `charged swing` = 256
- `spin` = 257

255 and 258 are both called `swing` by the game, so write them as numbers.

### `assert`
**Format:**
- `assert room (number)`
- `assert pos (x) (y) (optional tolerance, defaults to 0.001)`
- `assert hash (16 hex digits)`

**Examples:**
- `assert room 3`
- `assert pos 189.2 -255.5 0.01`
- `assert hash 98B3F0D1C2A4E677`

Checks the game and holds the run on this line if it does not match. The reason shows what was expected and what was found, such as `assert room: expected 3, actual 4`.

`room` is the room's index. `pos` compares the player's position, with the tolerance applied to each axis. `hash` compares the [world hash](#world-hash).

### `stop`
**Format:** `stop`

Ends the run and holds. The end of the file does the same. A [recording](controls.md#recording) is written in front of the `stop` the run is held on.

### `read`
**Format:** `read (path)`  
**Example:** `read parts/prologue.tas`

Plays another file at this point, as if its lines were written here. A file cannot read itself, directly or through other files, and reads go at most 16 files deep.

### `repeat`
**Format:**
```
repeat (count)
(lines)
end
```
**Example:**
```
repeat 12
  4,A
  4
end
```

Plays the lines between `repeat` and `end` that many times. Repeats can be nested. A movie can come to at most 1,000,000 lines once its repeats are written out.

### Labels
**Format:** `(name):`  
**Example:** `bridge:`

Names the line that follows, so `seek label bridge` over the [socket](protocol.md) goes to it. A label after the last line names the end of the movie.

A name is made of letters, digits, `_` and `-`, and starts with a letter or `_`. Upper and lower case differ. It has to be unique in the movie, counting the files it reads, and cannot be the name of a command or a header.

### Breakpoints
**Format:** `***`

Pauses play on this line. A restart (F7) fast forwards to the last breakpoint in the movie and pauses there, so keep one just before the part you are working on.

## World hash

The world hash is a 16 digit number that stands for the state of the game on a tick. The socket's [`status`](protocol.md#status-and-position-fields) reply carries it, and `assert hash` checks it.

It covers the room index, the room clock, the state of the random stream, the player's state machine and in-control timer, and the scene graph: each entity's type and local transform, each component's type, and the health and maximum health of each `CombatCore`. Floats are hashed by bit pattern.

Scenery that follows the camera is left out, so the hash is the same at any window size. An entity with a plain `AnimTile` component is skipped along with everything under it. An entity with a component derived from `AnimTile`, or a `MoonBoss`, is hashed without its transform.
