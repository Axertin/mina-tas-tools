#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "interp.hpp"
#include "takeover.hpp"

namespace tas
{

// Who the tick granted by the last frame belongs to.
enum class TickKind
{
    Free,   // nobody: the game runs on its own input
    Movie,  // the interpreter, which chose `pad`
    Record, // the player: the controller hook sets `pad` and `recorded`
    Launch, // a save launch, pad neutral
};

// A room arrival. Compared against the arrival with the same index in the previous pass.
struct Arrival
{
    std::uint32_t room = 0;
    std::uint64_t movie_tick = 0;
    std::size_t pc = 0;
    std::uint32_t rand[4] = {};
    bool rand_ok = false;
    float x = 0.0f, y = 0.0f;
};

// Everything one pass over the movie accumulates. A restart assigns a fresh one.
struct Run
{
    interp::Cursor cursor;
    takeover::State launch;

    TickKind next_tick = TickKind::Free;
    Pad pad;
    // Set by the controller hook when it latched a Record tick. `pad` is what it latched.
    bool recorded = false;

    // The step a resume starts on. It is not stopped at again.
    std::size_t resume_pc = kNoStep;
    std::uint32_t steps_left = 0; // ticks a `step n` still has to run

    // A stop raised while a tick ran. The next frame takes it.
    bool stop_pending = false;
    bool stop_holds = false; // enters Held, else Paused
    std::string stop_reason;
    // Why the host refused the step at the cursor, if it said.
    std::string refusal;

    std::uint64_t room_start_tick = 0; // movie tick of the last arrival
    std::vector<Arrival> arrivals;
};

} // namespace tas
