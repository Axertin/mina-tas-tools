#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "run.hpp"
#include "vclock.hpp"

struct MinaModAPI;

// Decides, once per frame loop iteration, whether the next iteration runs a tick and what
// pad it gets. Hotkey and socket commands, file reloads, seeks and breakpoints are all
// applied here.
namespace tas::transport
{

enum class Mode
{
    NoMovie,   // the game runs untouched
    Playing,   // paced
    Seeking,   // unpaced and mostly undrawn, until the target
    Recording, // paced, each tick's pad taken from the player and written to the movie
    Paused,    // stopped, play can resume
    Held,      // stopped for good: the movie ended or was refused
};

// What the overlay shows, as plain data.
struct Status
{
    bool overlay = true;
    Mode mode = Mode::NoMovie;
    std::string state;  // the mode in words, with a seek's target and progress
    std::string reason; // why the transport last stopped
    std::string note;   // the last refusal or notice
    std::uint64_t tick = 0;
    std::uint64_t movie_tick = 0;
    std::string file;
    std::uint32_t line = 0;
    std::size_t pc = 0;
    std::size_t steps = 0;
    std::uint32_t remaining = 0; // ticks left in the step at the cursor
    std::vector<std::string> upcoming;
    std::vector<std::string> errors; // of the last reload, when it failed
    double rate = 1.0;
    Pad pad;                           // the pad of the step at the cursor, or while recording the pad last latched
    bool recording = false;            // a take is open, running or paused
    std::vector<std::string> recorded; // its last few lines, the open one last
};

// Reads the settings and loads the movie they name, if any.
void init(MinaModAPI *mm, interp::Host &host);

// The frame function. Runs on the game thread once per loop iteration.
vclock::Next frame();

const Status &status();
Mode mode();
const Movie &movie();

// Records why the host is about to refuse the step at the cursor. The stop that follows
// reports it.
void refuse(std::string why);
// A notice not tied to a step: logged, shown on the overlay and sent as an error event.
void notice(const std::string &what);

// Logs a finished waitroom, waitcontrol or waitstate and tells every client.
void waited(const Step &s, std::uint32_t ticks);

// Per-run state, for the tick hooks.
Run &run();
// Fixed updates since the process started.
std::uint64_t &engine_tick();
// The arrivals of the pass before this one.
const std::vector<Arrival> &previous_arrivals();

} // namespace tas::transport
