#pragma once

#include <cstdint>

#include "loopfind.hpp"

// Controls how many fixed updates each iteration of the game's frame loop runs, by answering
// the loop's clock read with a time that only advances when the frame function says so.
//
// The loop reads the clock once at the top of an iteration and runs as many steps as fit in
// the time since the last read. A clock that moved by one step gives one step. A clock that
// did not move gives none, and Update and Render still run. Pause, single step and the hold
// after a movie's last line are zero-step iterations. A fast forward is one-step iterations
// with the draw skipped and no pacing.
//
// loopfind finds and proves every address this needs. If it cannot, the loop is left alone
// and the transport refuses to play a movie.
namespace tas::vclock
{

enum class Pace
{
    Hold, // no fixed update, drawn
    Play, // one fixed update, paced against the wall clock, drawn unless behind schedule
    Seek, // one fixed update, unpaced, mostly not drawn
};

// What the next iteration of the frame loop does.
struct Next
{
    Pace pace = Pace::Play;
    double rate = 1.0; // Play: speed, 1.0 is real time
};

// Called on the game thread once per iteration, after that iteration's step if it ran one.
using FrameFn = Next (*)();

// Records the frame function. The clock import and loop callbacks are swapped on the first
// fixed update, the first point where the loop can be found.
void init(FrameFn frame);

// Null while the frame loop is driven from here, or may yet be. Otherwise the reason it is
// not, and nothing calls the frame function.
const char *refusal();

// Ticks per second, from the tick length the FixedUpdate hook is handed. 120 until the first.
std::uint32_t tick_rate();
// Sizes the next iteration for a rate the game was just set to.
void set_tick_rate(std::uint32_t fps);

// The proved loop, null until it is taken over.
const loopfind::Loop *loop();

// True if the current iteration will be drawn. Settled before its tick's hooks run.
bool drawing();

// True if the current iteration has run a tick.
bool stepped();

// Call from the FixedUpdate hook. `caller` is an address inside Game::FixedUpdate, `dt` the
// tick length the hook was handed.
void on_fixed_update(const void *caller, float dt);

// Writes the iteration counters to the log.
void report();

} // namespace tas::vclock
