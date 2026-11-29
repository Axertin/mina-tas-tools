#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "record.hpp"
#include "transport.hpp"

// Shared by the transport's source files. Nothing else includes this.
namespace tas::transport
{

using ull = unsigned long long;

constexpr std::uint64_t kNever = ~0ull;

// Seek target: stops at a movie tick or before a step, whichever comes first.
struct Target
{
    std::uint64_t tick = kNever;
    std::size_t step = kNoStep;
    // How the step was named. Used to find it again after a reload.
    enum class By
    {
        Nothing,
        Place,     // `file` and `line`
        Label,     // `label`
        LastBreak, // the last breakpoint in the movie
    };
    By by = By::Nothing;
    std::string file;
    std::uint32_t line = 0;
    std::string label;
    const char *why = "seek"; // the reason the stop reports
};

// A recording in progress. Lasts through a pause, ends on a hold.
struct Take
{
    bool on = false;
    bool marked = false;     // its comment line is in the file
    bool stale = false;      // its lines cannot go into the file
    std::uint64_t began = 0; // movie tick
    record::Rle rle;
    std::string text;               // the file as the take last wrote it
    std::vector<std::string> lines; // the last few written, for the overlay
};

// A breakpoint set over the socket. Keeps the place it was asked for and is rebound when
// the movie changes.
struct Break
{
    int id = 0;
    std::string file; // as asked for, in the spelling Movie::files had then
    std::uint32_t line = 0;
    std::size_t step = kNoStep; // bound step, kNoStep while unbound
};

// A command's reply.
struct Reply
{
    bool ok = true;
    std::string text; // an error message, or the rest of an ok record starting with a comma
};

inline Reply fail(std::string why)
{
    return Reply{false, std::move(why)};
}

// Where the world is. Read once so a log line and an event agree.
struct Where
{
    int room = -1;
    double room_clock = -1.0;
    float x = 0.0f, y = 0.0f;
    std::uint64_t hash = 0;
};

// What load_hold and stutter_hold remember within one pass.
struct Holds
{
    std::chrono::steady_clock::time_point load_began;
    bool load_was = false, load_gave_up = false;
    std::uint32_t stutter_left = 0;
    std::uint64_t stutter_last = 0;
};

// All transport state the transport files share. Defined in transport.cpp.
struct State
{
    MinaModAPI *mm = nullptr;
    std::string path; // root movie, empty when none was ever named
    Movie movie;
    std::vector<Break> breaks;
    std::uint64_t tick = 0;          // fixed updates since the process started
    double rate = 1.0;               // playback speed
    std::vector<std::string> errors; // of the last reload, when it failed
    std::string note;                // last refusal or notice, for the overlay
    Status status;
    Take take;
    std::vector<Arrival> prev_arrivals; // arrivals of the pass before this one

    // restart() resets everything below.
    Run run;
    Holds holds;
    Mode mode = Mode::NoMovie;
    Target target;      // Seeking
    std::string reason; // Paused and Held
};
extern State g;

// transport.cpp
bool running();
bool stopped();
// Tells every client when the transport goes from stopped to running.
void announce_running();
// Enters Paused or Held, logs where the world stopped and tells every client. A hold ends
// a recording, a pause does not.
void stop(Mode mode, const std::string &reason);
// Starts a pass from the top. Seeks to the last breakpoint if there is one, else to `tick`
// if given, else plays.
void restart(std::uint64_t tick = kNever);
// Makes `next` the movie and rebinds the breakpoints and the seek in flight.
void set_movie(Movie next);
// True if replaying from the top rebuilds the world. That needs a first step that launches
// a save.
bool rebuilds_world(const Movie &m);
void forget_arrivals_from(std::size_t pc);
// Finds a seek's step again in the current movie. If the step is gone the seek falls back
// to the target's tick, which for a step target is the end.
void rebind(Target &t);
// As Movie::files spells a path: absolute, normalised, forward slashes.
std::string absolute_path(const std::string &path);

// transport_commands.cpp
// Queues hotkeys and socket lines and applies them in order. A save launch in flight always
// finishes: a command that moves the run waits for it, as does every command behind it,
// to keep replies in order.
void run_commands();
// Sends an event to every client, after the reply to the command being applied.
void emit(std::string event);
Reply play(std::uint32_t steps);
// "file:line" split at the last colon.
bool split_position(const std::string &s, std::string &file, std::uint32_t &line);
// The step a file and line name: the first step of that file at or after the line.
Reply resolve(const std::string &where, std::size_t &step);

// transport_report.cpp
const char *mode_name(Mode m);
// File and line of the step at the cursor, or of the last step when the cursor is past
// the end.
std::string file_here();
std::uint32_t line_here();
Where where();
// The fields a stopped event and a status reply share.
std::string position_json(const Where &w);
void say_hello();
// "file:line: message" as an error event.
void send_error(const std::string &e);
void send_running();
Reply status_reply();
Reply labels_reply();
// Writes the scene graph as the hash walks it, under a header line ending in the hash.
Reply hashdump(const std::string &named);
void refresh_status();

// transport_breaks.cpp
// True for a `***` step and for a step a socket breakpoint is bound to.
bool is_break(std::size_t step);
std::size_t last_breakpoint();
void bind_breaks();
// Tells every client where each breakpoint is.
void send_breakpoints();
Reply add_break(const std::string &place);
// `what` is an id, or the place a breakpoint was asked for.
Reply remove_break(const std::string &what);

// transport_reload.cpp
// Reparses the movie when the root file or any file it reads has a new stamp.
void poll_files(bool force);
// The `restart` command: takes the movie from disk and starts a pass from the top. If the
// file has errors the loaded movie is replayed.
Reply reload_and_restart();
Reply load(const std::string &named);
// True if a watched file changed since it was last read.
bool disk_changed();
// Makes the next poll read every watched file again.
void forget_stamps();
// Records the file's current stamp as read.
void restamp(const std::string &path);

// transport_record.cpp
// Starts a take from a hold at the end of the movie, resumes a paused one, or ends one.
Reply set_recording(bool on);
// Adds the tick the controller hook latched to the take.
void take_tick();
// Ends the take and writes its open run. The caller sets the mode.
void close_take();
// Ends the take and holds where a replay of the movie would hold.
void end_take();

} // namespace tas::transport
