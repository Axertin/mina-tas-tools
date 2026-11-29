// Commands from the socket and the hotkeys, applied in the order they arrive.

#include <chrono>
#include <cstdlib>

#include "MinaModEnums.h"
#include "command.hpp"
#include "config.hpp"
#include "log.hpp"
#include "probes.hpp"
#include "telemetry.hpp"
#include "text.hpp"
#include "transport_state.hpp"

namespace tas::transport
{
namespace
{

std::vector<Command> g_queue;

// Events raised while a command is applied wait here until its reply is sent, so a client
// reads the reply first.
bool g_applying = false;
std::vector<std::string> g_held_events;

} // namespace

void emit(std::string event)
{
    if (g_applying)
        g_held_events.push_back(std::move(event));
    else
        telemetry::send(telemetry::kEveryone, std::move(event));
}

bool split_position(const std::string &s, std::string &file, std::uint32_t &line)
{
    const std::size_t colon = s.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= s.size())
        return false;
    char *end = nullptr;
    const unsigned long n = strtoul(s.c_str() + colon + 1, &end, 10);
    if (*end != '\0' || n == 0)
        return false;
    file = s.substr(0, colon);
    line = static_cast<std::uint32_t>(n);
    return true;
}

Reply resolve(const std::string &where, std::size_t &step)
{
    std::string file;
    std::uint32_t line = 0;
    if (!split_position(where, file, line))
        return fail("expected <file>:<line>, got '" + where + "'");
    const int f = g.movie.find_file(file);
    if (f < 0)
        return fail("the movie reads no file matching '" + file + "'");
    step = g.movie.step_at(f, line);
    if (step >= g.movie.steps.size())
        return fail(fmt("there is no step at or after %s:%u", g.movie.files[static_cast<std::size_t>(f)].c_str(), line));
    return Reply{};
}

Reply play(std::uint32_t steps)
{
    if (g.take.on)
    {
        g.mode = Mode::Recording;
        g.reason.clear();
        g.run.steps_left = steps;
        return Reply{};
    }
    switch (g.mode)
    {
    case Mode::NoMovie:
        return fail("no movie is loaded");
    case Mode::Held:
        return fail("held (" + g.reason + "): there is nothing to play. Edit the movie, restart or seek");
    case Mode::Paused:
        g.run.resume_pc = g.run.cursor.pc;
        break;
    default:
        break;
    }
    g.mode = Mode::Playing;
    g.target = Target{};
    g.reason.clear();
    g.run.steps_left = steps;
    return Reply{};
}

namespace
{

bool behind_cursor(const Target &t)
{
    const interp::Cursor &c = g.run.cursor;
    if (t.step != kNoStep)
        return t.step < c.pc || (t.step == c.pc && c.done > 0);
    return t.tick < c.movie_tick;
}

// A target behind the cursor is reached by replaying from the top.
Reply seek(Target t)
{
    if (g.mode == Mode::NoMovie)
        return fail("no movie is loaded");
    if (behind_cursor(t))
    {
        if (!rebuilds_world(g.movie))
            return fail("the target is behind the cursor, and going back means replaying from the top, which this movie cannot do because it "
                        "does not begin with loadsave");
        restart();
    }
    g.run.resume_pc = kNoStep;
    g.mode = Mode::Seeking;
    g.target = t;
    g.reason.clear();
    return Reply{};
}

Reply seek_tick(std::uint64_t tick, const char *why = "seek")
{
    Target t;
    t.tick = tick;
    t.why = why;
    return seek(t);
}

Reply seek_label(const std::string &name)
{
    Target t;
    t.by = Target::By::Label;
    t.label = name;
    t.step = g.movie.label(name);
    if (t.step == kNoStep)
        return fail("the movie has no label '" + name + "'");
    // A label after the last step names the end.
    rebind(t);
    return seek(t);
}

Reply seek_place(const std::string &place)
{
    Target t;
    if (const Reply r = resolve(place, t.step); !r.ok)
        return r;
    t.by = Target::By::Place;
    split_position(place, t.file, t.line);
    return seek(t);
}

Reply pause()
{
    if (g.mode == Mode::NoMovie)
        return fail("no movie is loaded");
    // Reported again when already stopped, so a pause is always followed by a stopped event.
    stop(g.mode == Mode::Held ? Mode::Held : Mode::Paused, stopped() ? g.reason : "pause");
    return Reply{};
}

// True if a command leaves the end of the movie. A recording ends first.
bool ends_recording(const Command &c)
{
    switch (c.kind)
    {
    case Command::Step:
        return c.n < 0;
    case Command::SeekTick:
    case Command::SeekLine:
    case Command::SeekLabel:
    case Command::SeekRoom:
    case Command::SeekEnd:
    case Command::FastToggle:
    case Command::Restart:
    case Command::Load:
        return true;
    default:
        return false;
    }
}

// True if a command starts, stops or moves the run. The rest query it or set something
// beside it.
bool moves_the_run(const Command &c)
{
    switch (c.kind)
    {
    case Command::Play:
    case Command::Pause:
    case Command::Toggle:
    case Command::Step:
    case Command::SeekTick:
    case Command::SeekLine:
    case Command::SeekLabel:
    case Command::SeekRoom:
    case Command::SeekEnd:
    case Command::FastToggle:
    case Command::Restart:
    case Command::Record:
    case Command::RecordToggle:
    case Command::Load:
        return true;
    default:
        return false;
    }
}

Reply apply(const Command &c)
{
    if (ends_recording(c))
        end_take();
    switch (c.kind)
    {
    case Command::Bad:
        return fail(c.text);
    case Command::Play:
        return play(0);
    case Command::Pause:
        return pause();
    case Command::Toggle:
        return running() ? pause() : play(0);
    case Command::Step:
    {
        // The parser keeps n nonzero and within kMaxStepTicks.
        if (c.n > 0)
            return play(static_cast<std::uint32_t>(c.n));
        const std::uint64_t back = static_cast<std::uint64_t>(-c.n);
        return seek_tick((g.run.cursor.movie_tick > back) ? g.run.cursor.movie_tick - back : 0, "step");
    }
    case Command::SeekTick:
        return seek_tick(static_cast<std::uint64_t>(c.n));
    case Command::SeekLabel:
        return seek_label(c.text);
    case Command::SeekLine:
        return seek_place(c.text);
    case Command::SeekRoom:
        if (g.run.room_start_tick == 0)
            return fail("no room has been entered yet");
        return seek_tick(g.run.room_start_tick);
    case Command::SeekEnd:
        return seek(Target{});
    case Command::FastToggle:
        return (g.mode == Mode::Seeking) ? pause() : (g.mode == Mode::Held) ? play(0) : seek(Target{});
    case Command::Restart:
        return reload_and_restart();
    case Command::Record:
        return set_recording(c.n != 0);
    case Command::RecordToggle:
        return set_recording(!g.take.on);
    case Command::Overlay:
        g.status.overlay = !g.status.overlay;
        return Reply{};
    case Command::BreakAt:
        return add_break(c.text);
    case Command::Unbreak:
        return remove_break(c.text);
    case Command::UnbreakAll:
        g.breaks.clear();
        return Reply{};
    case Command::Rate:
        g.rate = c.x;
        return Reply{true, fmt(",\"rate\":%.3f", g.rate)};
    case Command::Watch:
        if (c.client > 0)
            telemetry::set_watch(c.client, c.n != 0);
        return Reply{};
    case Command::Load:
        return load(c.text);
    case Command::GetStatus:
        return status_reply();
    case Command::Labels:
        return labels_reply();
    case Command::HashDump:
        return hashdump(c.text);
    }
    return fail("unhandled command");
}

// How long F6 is held before it repeats.
constexpr std::chrono::milliseconds kRepeatDelay{500};

// Steps a second while F6 is held past kRepeatDelay. `step_repeat` in mina-tas.cfg, 0 is off.
double step_repeat()
{
    const char *v = config::get("step_repeat");
    const double n = (v != nullptr) ? std::strtod(v, nullptr) : 10.0;
    return (n > 0.0) ? n : 0.0;
}

// F5 to F12 from the raw key array, edge detected, as commands. A held F6 repeats.
void collect_hotkeys()
{
    using clock = std::chrono::steady_clock;
    static const double repeat = step_repeat();
    static clock::time_point next_repeat;
    static const Command::Kind kKeys[8] = {Command::Toggle,       Command::Step,     Command::Restart,       Command::Overlay,
                                           Command::RecordToggle, Command::SeekRoom, Command::Bad /* F11 */, Command::FastToggle};
    static bool was[8] = {};
    const float *keys = probes::keys();
    if (keys == nullptr)
        return;
    for (std::size_t i = 0; i < 8; ++i)
    {
        const bool down = keys[YC_KEY_F5 + i] != 0.0f;
        bool fire = down && !was[i];
        if (kKeys[i] == Command::Step && down && repeat > 0.0)
        {
            const clock::time_point now = clock::now();
            if (fire)
            {
                next_repeat = now + kRepeatDelay;
            }
            else if (now >= next_repeat)
            {
                fire = true;
                next_repeat = now + std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(1.0 / repeat));
            }
        }
        if (fire && kKeys[i] != Command::Bad)
        {
            Command c;
            c.kind = kKeys[i];
            c.n = 1;
            g_queue.push_back(c);
        }
        was[i] = down;
    }
}

// Sends a command's reply to the client that asked. A hotkey has no client, so its refusal
// goes to the overlay and the log.
void answer(const Command &c, const Reply &r)
{
    const std::string id = c.id.empty() ? std::string() : ",\"id\":" + jstr(c.id);
    if (c.client > 0)
        telemetry::send(c.client, r.ok ? "{\"ok\":" + jstr(c.verb) + id + r.text + "}" : "{\"error\":" + jstr(r.text) + id + "}");
    else if (!r.ok)
    {
        g.note = r.text;
        plog("refused: %s", r.text.c_str());
    }
}

} // namespace

void run_commands()
{
    collect_hotkeys();
    telemetry::Line line;
    while (telemetry::poll(line))
    {
        Command c = parse_command(line.text);
        c.client = line.client;
        g_queue.push_back(std::move(c));
    }
    std::size_t done = 0;
    for (; done < g_queue.size(); ++done)
    {
        const Command &c = g_queue[done];
        if (takeover::active(g.run.launch) && moves_the_run(c))
            break;
        g_applying = true;
        const Reply r = apply(c);
        announce_running();
        g_applying = false;
        answer(c, r);
        for (std::string &e : g_held_events)
            telemetry::send(telemetry::kEveryone, std::move(e));
        g_held_events.clear();
    }
    g_queue.erase(g_queue.begin(), g_queue.begin() + static_cast<std::ptrdiff_t>(done));
}

} // namespace tas::transport
