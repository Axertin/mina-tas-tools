#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "movie.hpp"

// Walks a movie one tick at a time. Everything it needs from the game goes through Host, so
// a host test can drive it.
namespace tas::interp
{

constexpr std::uint32_t kNoRoom = 0xFFFFFFFFu;
constexpr std::int32_t kNoPlayer = -1;
constexpr std::int32_t kNoStateReader = -2;
// Ticks a waitroom, waitcontrol or waitstate polls before the movie stops.
constexpr std::uint32_t kWaitCap = 3600;

struct Host
{
    virtual ~Host() = default;
    // Room index, kNoRoom while there is none.
    virtual std::uint32_t room() = 0;
    // True once the current room has finished arriving.
    virtual bool room_ready() = 0;
    // 1 in control, 0 not, -1 if it cannot be read. -1 stops the movie at a waitcontrol.
    virtual int control() = 0;
    // Player state. kNoPlayer while there is no player, kNoStateReader if the build cannot
    // read it.
    virtual std::int32_t player_state() = 0;
    // The player's position. False while there is none.
    virtual bool position(float &x, float &y) = 0;
    // The world hash a stop reports.
    virtual std::uint64_t world_hash() = 0;
    // Runs a loadsave, writesave, gotostate or seed step. False stops the movie.
    virtual bool run(const Step &s) = 0;
    // Called when a waitroom, waitcontrol or waitstate ends, with the ticks it took.
    virtual void waited(const Step &s, std::uint32_t ticks) = 0;
};

struct Cursor
{
    std::size_t pc = 0;
    std::uint32_t done = 0;            // ticks already granted to steps[pc]
    std::uint64_t movie_tick = 0;      // ticks granted to the movie so far
    std::uint32_t wait_from = kNoRoom; // the room a waitroom is leaving
};

enum class Outcome
{
    Tick,        // the next tick is the movie's, and the cursor is already past it
    Launch,      // a loadsave began, the next ticks are the launch's
    Breakpoint,  // stop_before named the step at the cursor
    Stop,        // a stop line, the cursor stays on it
    End,         // no steps left
    WaitTimeout, // a waitroom, waitcontrol or waitstate ran out
    Assert,      // an assert failed, the cursor stays on it
    Failed,      // the host refused a command
};

struct Result
{
    Outcome outcome = Outcome::End;
    const Step *input = nullptr; // on Tick, the input step to latch, or null for a neutral pad
    std::string message;         // on Assert, what was expected and what was found
};

// Called for each step the cursor reaches, before the step starts. True stops there.
using StopBefore = std::function<bool(std::size_t)>;

// Runs untimed steps up to the step that takes the next tick, and grants it that tick.
Result advance(const Movie &movie, Cursor &cur, Host &host, const StopBefore &stop_before);

} // namespace tas::interp
