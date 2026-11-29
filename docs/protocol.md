# Socket protocol

This page is for writing tools that drive the mod. [`tools/tasctl.py`](#toolstasctlpy) and the debug adapter in `client/` are two such tools.

The mod listens on TCP `127.0.0.1:27777` and takes up to four clients. Both directions are text, one line per message. A client sends a command as plain words, and the mod sends JSON objects. The protocol version is 2, and a client should refuse any other.

The first line a client receives is the hello. `revision` is the game's build number, and `movie` is empty when no movie is loaded.

```
{"event":"hello","protocol":2,"revision":149150,"movie":"/path/to/movie.tas"}
```

Every command gets one reply, in order, to the client that sent it: `{"ok":"(verb)",...}` or `{"error":"(message)"}`. A command can start with an `@(id)` word, and the reply then carries `"id":"(id)"`. Events are `{"event":"(name)",...}` and go to every client. A reply arrives before any event its command caused. Skip events and fields you do not know.

```
@17 seek tick 900
{"ok":"seek","id":"17"}
{"event":"running","state":"seeking","target":{"tick":900}}
{"event":"stopped","state":"paused","reason":"seek","file":"/path/to/movie.tas","line":9,"tick":2954,"movie_tick":900,"room":0,"room_clock":5.699968,"x":189.2000,"y":-255.5000,"hash":"98B3F0D1C2A4E677","recording":false}
@18 fly
{"error":"unknown command. The commands are ...","id":"18"}
```

## Commands

| Format | Effect | Reply fields |
|---|---|---|
| `load (path)` | Make the file the movie and restart, unless it has errors. The path is the rest of the line. | `movie`, `state` |
| `play` | Play at the paced rate from the cursor. An error when held. | |
| `pause` | Stop before the next tick. A `stopped` event follows even when already stopped. | |
| `step (optional n)` | Run n movie ticks and pause. Defaults to 1. A negative n goes back. Not 0, and at most 1,000,000,000 either way. | |
| `seek tick (n)` | Go to movie tick n and pause. | |
| `seek (file):(line)` | Go to just before the first step at or after that line, and pause. | |
| `seek label (name)` | Go to just before the step the [label](commands.md#labels) names, and pause. | |
| `seek end` | Fast forward to the end of the movie. | |
| `restart` | Read the movie again and start from the top. If it has errors, the loaded movie restarts. | `state` |
| `record`, `record on` | Start a recording, paused. Only from a hold with reason `stop` or `end`, and an error when already recording. A `stopped` event with reason `record` follows. `play` runs the recording and `step` records n ticks. | |
| `record off` | End the recording and hold. An error when not recording. | |
| `break (file):(line)` | Add a breakpoint on the first step at or after that line. An error when there is none. | breakpoint fields, `count` |
| `unbreak (number)` | Remove the breakpoint with that number. | `removed`, `count` |
| `unbreak (file):(line)` | Remove every breakpoint asked for at that place. | `removed`, `count` |
| `unbreak all` | Remove every socket breakpoint. | |
| `rate (x)` | Set paced playback to x times real time, from 0.1 to 8. | `rate` |
| `watch on`, `watch off` | Start or stop `tick` events for this client. | |
| `status` | Report where the run is. | see [below](#status-and-position-fields) |
| `labels` | List the movie's labels. | `labels`: array of `{name, file, line}` |
| `hashdump (path)` | Write every input of the [world hash](commands.md#world-hash) to a file, one per line. The path is the rest of the line. | `path`, `nodes`, `hash` |

Going back is a restart and a fast forward from the top, which needs a movie that begins with `loadsave`. A seek passes breakpoints and ends in a `stopped` with reason `seek` (`step` for a negative step), or in a hold if the movie ends first.

While a `loadsave` is launching, commands that start, stop or move the run wait for it, and so do the commands queued behind them.

A `(file)` matches a file the movie reads by its full path or by the end of it (`parts/prologue.tas`, `prologue.tas`).

Socket breakpoints behave like `***` lines, and they outlast the client that set them. `restart`, `load`, any `seek` and a negative `step` end a recording first.

## Events

| Event | Fields | Sent when |
|---|---|---|
| `hello` | `protocol`, `revision`, `movie` | A client connects. |
| `stopped` | `state`, `reason`, and the [position fields](#status-and-position-fields) | The run pauses or holds. |
| `running` | `state` (`playing`, `seeking`, `recording`), `target` on a seek | The run goes from stopped or no movie to running. |
| `error` | `file`, `line`, `message` | One per parse error on a reload, `restart` or `load`, and one for a refused step or a notice. `line` is 0 for a whole file, `file` is empty for a notice. |
| `reloaded` | `movie`, `restarted`, `first_changed_step`, `state`, `message` | A changed movie file parsed without errors. `message` begins `refused` when the change was not taken. |
| `breakpoints` | `breakpoints`: array of breakpoint fields | After a reload is taken and after a `load`. Lists every socket breakpoint. |
| `waited` | `file`, `line`, `ticks`, `command` | A `waitroom`, `waitcontrol` or `waitstate` ends. |
| `tick` | see [Tick records](#tick-records) | Every fixed update, to clients with `watch on`. Not sent while seeking. |

`target` is `{"tick":n}`, `{"file":...,"line":n}` or `{"end":true}`.

Breakpoint fields: `breakpoint` (its number), `bound`, `file` and `line` (the step it is bound to, or the place asked for when unbound), `asked_file`, `asked_line`.

A change at or after the cursor replaces the movie in place, and the run plays on if it was held on `stop`, `end` or an assert. A change behind the cursor restarts, seeks to the last breakpoint or else to the cursor's movie tick, and pauses. It is refused when the movie does not begin with `loadsave`.

### Stop reasons

| State | Reason starts with | Meaning |
|---|---|---|
| `paused` | `pause`, `step`, `seek`, `breakpoint` | The command or breakpoint that paused it. |
| `paused` | `record` | A recording started and waits for `play` or `step`. `recording` is true. |
| `paused` | `reload` | A reload restarted the run and sought back to the cursor. |
| `paused` | `desync` | A room was entered on a different tick, position or random state than on the previous pass. |
| `held` | `stop`, `end` | A `stop` line or the end of the movie. |
| `held` | `assert` | A failed assert, with expected and actual values. `file` and `line` are the assert. |
| `held` | `wait timeout` | A `waitroom`, `waitcontrol` or `waitstate` passed 3600 ticks. |
| `held` | `refusal` | The mod could not carry out a step. |

Play can resume from `paused`. It cannot from `held`.

## Status and position fields

`status` replies with all of these. `stopped` carries all but `movie`, `rate` and `errors`.

| Field | Meaning |
|---|---|
| `state` | `nomovie`, `playing`, `seeking`, `recording`, `paused` or `held` |
| `reason` | Why the run is stopped, empty while running |
| `movie` | Root movie file |
| `rate` | Paced playback rate |
| `errors` | Count of parse errors from the last failed reload |
| `file`, `line` | The step the next tick would execute, or the last step past the end |
| `tick` | Fixed updates since the game started |
| `movie_tick` | Ticks the movie has consumed this pass. Launch ticks are not counted. |
| `room`, `room_clock` | Room index and room clock, both -1 outside a room |
| `x`, `y` | Player position |
| `hash` | World hash, 16 hex digits |
| `recording` | True while a recording is in progress, including a pause inside one |

## Tick records

| Field | Meaning |
|---|---|
| `tick`, `movie_tick`, `file`, `line`, `room`, `room_clock`, `x`, `y` | As above |
| `pc`, `steps` | Index of the step at the cursor, and the step count |
| `remaining` | Ticks left in the current input or `wait` line |
| `state` | Transport state as the overlay words it |
| `dropped` | Tick records lost to slow readers |
| `buttons`, `btn` | Buttons held this tick, as a bit mask and as names |
| `lx`, `ly`, `rx`, `ry` | Stick axes |
| `rand` | Four words of the random stream's state |
| `player` | Object, below |

`player` fields: `proved` (false when the mod could not confirm its offsets on this build, and the rest then mean nothing), `state`, `state_name`, `next`, `ticks_in_state`, `weapon`, `charge`, `charge_live`, `threshold`, `max`, `grace`, `charged`, `latch`, `can_charge`, `can_continue`, `control`, `control_known`.

## Paths

`file` and `movie` fields are absolute paths with forward slashes, with a drive letter on Windows. Paths in commands are compared after resolving `.` and `..`. On Windows a backslash is also a separator, ASCII case is ignored, and a rooted path with no drive is on the game's drive. A relative `load` path is relative to the game's working directory.

Under Wine the Linux root is drive `Z:`, so a Linux path works in a command and comes back as `Z:/...`.

## tools/tasctl.py

```
tasctl.py (command...)         send a command, print the reply
tasctl.py -w (command...)      also print the stopped event that follows
tasctl.py wait (optional reason)   print the next stopped event
tasctl.py event (name)         print the next event of that name
tasctl.py -t (seconds) ...     timeout, defaults to 60
```

**Examples:**
```
tools/tasctl.py -w seek tick 900     # go to movie tick 900 and pause
tools/tasctl.py -w step -5           # five ticks back
tools/tasctl.py status               # where the run is, with the world hash
```

Exit status: 0 ok, 1 error reply, 2 cannot connect, 3 timeout, 4 stopped for a reason other than the one asked for. An id can be put in front by hand (`tasctl.py @7 status`).
