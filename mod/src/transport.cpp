#include "transport.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <utility>

#include "config.hpp"
#include "log.hpp"
#include "probes.hpp"
#include "telemetry.hpp"
#include "text.hpp"
#include "transport_state.hpp"

namespace tas::transport
{

State g;

namespace
{

// A load still outstanding after this long no longer holds ticks.
constexpr double kLoadTimeoutMs = 60000.0;

interp::Host *g_host = nullptr;

// True if clients were last told the transport is running.
bool g_announced = false;

// A process's first save launch differs from later ones. One is run and discarded before
// the first movie that launches a save.
enum class Warm
{
    Cold,
    Launching,
    Done,
};
Warm g_warm = Warm::Cold;

// Test levers from mina-tas.cfg. `fast` starts every run as a seek to the end.
// `stutter = M:K` holds for K iterations after every M movie ticks.
bool g_fast = false;
std::uint32_t g_stutter_every = 0;
std::uint32_t g_stutter_length = 0;

const vclock::Next kHold{vclock::Pace::Hold, 1.0};

} // namespace

bool running()
{
    return g.mode == Mode::Playing || g.mode == Mode::Seeking || g.mode == Mode::Recording;
}

bool stopped()
{
    return g.mode == Mode::Paused || g.mode == Mode::Held;
}

std::string absolute_path(const std::string &path)
{
    std::error_code ec;
    const std::filesystem::path abs = std::filesystem::absolute(path, ec);
    return (ec ? std::filesystem::path(path) : abs).lexically_normal().generic_string();
}

void stop(Mode mode, const std::string &reason)
{
    if (mode == Mode::Held)
        close_take();
    g.mode = mode;
    g.reason = reason;
    g.target = Target{};
    g.run.steps_left = 0;
    g_announced = false;

    const Where w = where();
    plog("%s at tick %llu, movie tick %llu, room clock %.6f, pos (%.4f, %.4f), world %016llX, %s:%u, reason: %s", mode_name(mode), static_cast<ull>(g.tick),
         static_cast<ull>(g.run.cursor.movie_tick), w.room_clock, static_cast<double>(w.x), static_cast<double>(w.y), static_cast<ull>(w.hash),
         file_here().c_str(), line_here(), reason.c_str());
    if (mode == Mode::Held)
        vclock::report();
    emit(fmt("{\"event\":\"stopped\",\"state\":\"%s\",\"reason\":%s,%s}", mode_name(mode), jstr(reason).c_str(), position_json(w).c_str()));
}

bool rebuilds_world(const Movie &m)
{
    for (const Step &s : m.steps)
        if (s.cmd != Cmd::Breakpoint)
            return s.cmd == Cmd::LoadSave;
    return false;
}

void forget_arrivals_from(std::size_t pc)
{
    while (!g.prev_arrivals.empty() && g.prev_arrivals.back().pc >= pc)
        g.prev_arrivals.pop_back();
}

void restart(std::uint64_t tick)
{
    plog("restart: leaving movie tick %llu, engine tick %llu", static_cast<ull>(g.run.cursor.movie_tick), static_cast<ull>(g.tick));

    // This pass's arrivals replace the ones they were checked against.
    if (g.prev_arrivals.size() < g.run.arrivals.size())
        g.prev_arrivals.resize(g.run.arrivals.size());
    std::copy(g.run.arrivals.begin(), g.run.arrivals.end(), g.prev_arrivals.begin());

    g.run = Run{};
    g.holds = Holds{};
    g.mode = Mode::NoMovie;
    g.target = Target{};
    g.reason.clear();
    if (g.movie.steps.empty())
        return;
    const std::size_t at = last_breakpoint();
    if (at != kNoStep)
    {
        g.mode = Mode::Seeking;
        g.target.step = at;
        g.target.by = Target::By::LastBreak;
        g.target.why = "breakpoint";
    }
    else if (tick != kNever || g_fast)
    {
        g.mode = Mode::Seeking;
        g.target.tick = tick;
        g.target.why = (tick != kNever) ? "reload" : "seek";
    }
    else
    {
        g.mode = Mode::Playing;
    }
    plog("restart: %s from the top of %s, %llu steps, %llu ticks, seed 0x%08X", mode_name(g.mode), g.path.c_str(), static_cast<ull>(g.movie.steps.size()),
         static_cast<ull>(g.movie.total_ticks()), g.movie.seed);
}

void announce_running()
{
    const bool now = running();
    if (now && !g_announced)
        send_running();
    g_announced = now;
}

void rebind(Target &t)
{
    switch (t.by)
    {
    case Target::By::Nothing:
        return;
    case Target::By::Place:
    {
        const int f = g.movie.find_file(t.file);
        t.step = (f < 0) ? kNoStep : g.movie.step_at(f, t.line);
        break;
    }
    case Target::By::Label:
        t.step = g.movie.label(t.label);
        break;
    case Target::By::LastBreak:
        t.step = last_breakpoint();
        break;
    }
    if (t.step >= g.movie.steps.size())
        t.step = kNoStep;
}

void set_movie(Movie next)
{
    g.movie = std::move(next);
    bind_breaks();
    rebind(g.target);
}

namespace
{

// True while a load is in flight. Ticks wait for it, so the load lands on the same tick at
// any speed. Gives up once per load after kLoadTimeoutMs.
bool load_hold()
{
    using clock = std::chrono::steady_clock;
    Holds &h = g.holds;
    const auto ms = [&] { return std::chrono::duration<double, std::milli>(clock::now() - h.load_began).count(); };
    const bool now = probes::load_outstanding();
    if (now && !h.load_was)
    {
        h.load_began = clock::now();
        h.load_gave_up = false;
    }
    if (!now && h.load_was)
        plog("load: held after tick %llu for %.0f ms", static_cast<ull>(g.tick), ms());
    h.load_was = now;
    if (now && !h.load_gave_up && ms() > kLoadTimeoutMs)
    {
        h.load_gave_up = true;
        plog("load: still outstanding after %.0f seconds at tick %llu, so ticks are no longer held for it", kLoadTimeoutMs / 1000.0, static_cast<ull>(g.tick));
    }
    return now && !h.load_gave_up;
}

// True on iterations the `stutter` setting holds.
bool stutter_hold()
{
    Holds &h = g.holds;
    const std::uint64_t mt = g.run.cursor.movie_tick;
    if (g_stutter_every > 0 && mt > 0 && mt != h.stutter_last && mt % g_stutter_every == 0)
    {
        h.stutter_last = mt;
        h.stutter_left = g_stutter_length;
    }
    if (h.stutter_left == 0)
        return false;
    --h.stutter_left;
    return true;
}

// Launches the canonical save once and discards it, through the same step as a movie's
// `loadsave new`.
void warm_up()
{
    g_warm = Warm::Done;
    Step s;
    s.cmd = Cmd::LoadSave;
    s.text = "new";
    if (g_host->run(s))
    {
        plog("warm-up: launching once and throwing it away, so the movie's own first pass is a second pass");
        g_warm = Warm::Launching;
    }
    g.run.refusal.clear();
}

// Holds the movie on a step the host refused. Reports why to the overlay, the log and
// every client.
void stop_refused(const std::string &why)
{
    const std::string file = file_here();
    const std::uint32_t line = line_here();
    stop(Mode::Held, "refusal: " + why);
    emit(fmt("{\"event\":\"error\",\"file\":%s,\"line\":%u,\"message\":%s}", jstr(file).c_str(), line, jstr(why).c_str()));
}

// Takes a stop raised while the last tick ran.
void take_pending_stop()
{
    if (!g.run.stop_pending)
        return;
    g.run.stop_pending = false;
    if (!stopped() && g.mode != Mode::NoMovie)
        stop(g.run.stop_holds ? Mode::Held : Mode::Paused, g.run.stop_reason);
}

// Runs the movie up to its next tick and sets that tick's pad. False if the movie stopped
// first.
bool grant_movie_tick()
{
    const bool seeking = g.mode == Mode::Seeking;
    if (seeking && g.run.cursor.movie_tick >= g.target.tick)
    {
        stop(Mode::Paused, g.target.why);
        return false;
    }
    // A seek stops only at its target. Play stops at every breakpoint but the one it resumed on.
    const auto stop_before = [&](std::size_t i) { return seeking ? i == g.target.step : (i != g.run.resume_pc && is_break(i)); };
    const interp::Result r = interp::advance(g.movie, g.run.cursor, *g_host, stop_before);
    switch (r.outcome)
    {
    case interp::Outcome::Tick:
        if (r.input != nullptr)
            g.run.pad = Pad{r.input->buttons, r.input->lx, r.input->ly, r.input->rx, r.input->ry};
        g.run.next_tick = TickKind::Movie;
        g.run.resume_pc = kNoStep;
        return true;
    case interp::Outcome::Launch:
        g.run.next_tick = TickKind::Launch;
        return true;
    case interp::Outcome::Breakpoint:
        stop(Mode::Paused, seeking ? g.target.why : "breakpoint");
        break;
    case interp::Outcome::Stop:
        stop(Mode::Held, "stop");
        break;
    case interp::Outcome::End:
        stop(Mode::Held, "end");
        break;
    case interp::Outcome::Assert:
        stop(Mode::Held, r.message);
        break;
    case interp::Outcome::WaitTimeout:
        stop(Mode::Held, fmt("wait timeout: %s gave up after %u ticks", cmd_name(g.movie.steps[g.run.cursor.pc].cmd), interp::kWaitCap));
        break;
    case interp::Outcome::Failed:
        stop_refused(g.run.refusal.empty() ? step_text(g.movie.steps[g.run.cursor.pc]) + " could not be carried out, see the log" : g.run.refusal);
        break;
    }
    return false;
}

// Decides the next iteration. When it grants the movie a tick, the cursor is already past
// that tick and the pad is set.
vclock::Next decide()
{
    g.run.next_tick = TickKind::Free;
    take_pending_stop();
    if (g.mode == Mode::NoMovie)
        return vclock::Next{vclock::Pace::Play, 1.0};
    if (stopped())
        return kHold;

    if (const char *why = vclock::refusal())
    {
        stop_refused(std::string("no movie plays, because the game's frame loop was not taken over: ") + why);
        return kHold;
    }
    if (stutter_hold() || load_hold())
        return kHold;

    if (takeover::failed(g.run.launch))
    {
        stop_refused("the save launch did not complete, see the log");
        return kHold;
    }
    if (!takeover::active(g.run.launch))
    {
        if (g_warm == Warm::Launching)
            g_warm = Warm::Done;
        else if (g_warm == Warm::Cold && rebuilds_world(g.movie))
            warm_up();
    }

    g.run.pad = Pad{};
    if (takeover::active(g.run.launch))
    {
        g.run.next_tick = TickKind::Launch;
    }
    else if (g.mode == Mode::Recording)
    {
        ++g.run.cursor.movie_tick;
        g.run.next_tick = TickKind::Record;
    }
    else if (!grant_movie_tick())
    {
        return kHold;
    }

    // A launch's ticks are not the movie's, so `step` does not count them.
    const bool counted = g.run.next_tick == TickKind::Movie || g.run.next_tick == TickKind::Record;
    if (counted && g.run.steps_left > 0 && --g.run.steps_left == 0)
    {
        g.run.stop_pending = true;
        g.run.stop_holds = false;
        g.run.stop_reason = "step";
    }
    return vclock::Next{(g.mode == Mode::Seeking) ? vclock::Pace::Seek : vclock::Pace::Play, g.rate};
}

void read_settings()
{
    g_fast = config::on("fast");
    if (const char *v = config::get("stutter"))
    {
        char *colon = nullptr;
        g_stutter_every = static_cast<std::uint32_t>(strtoul(v, &colon, 10));
        g_stutter_length = (*colon == ':') ? static_cast<std::uint32_t>(strtoul(colon + 1, nullptr, 10)) : 0;
        if (g_stutter_length == 0)
            g_stutter_every = 0;
    }
    if (g_fast || g_stutter_every > 0)
        plog("test levers: fast %d, stutter %u:%u", g_fast ? 1 : 0, g_stutter_every, g_stutter_length);

    for (const auto &[key, value] : config::entries())
    {
        std::string why;
        if (key.rfind("key.", 0) == 0 && !record::bind_key(key.substr(4), value, why))
            plog("mina-tas.cfg: %s: %s", key.c_str(), why.c_str());
    }

    // The settings file names only the movie a session starts with. `load` names another.
    // A relative path here is inside the mod's directory.
    const char *movie = config::get("movie");
    if (movie != nullptr && movie[0] != '\0')
        g.path = absolute_path(under(config::dir(), movie));
    if (g.path.empty())
        plog("movie: mina-tas.cfg names none (a line `movie = <path>`), so one has to be given with `load`");
    else
        plog("movie: %s", g.path.c_str());
}

} // namespace

void init(MinaModAPI *mm, interp::Host &host)
{
    g.mm = mm;
    g_host = &host;
    read_settings();
    say_hello();
    poll_files(true);
    announce_running();
    refresh_status();
}

vclock::Next frame()
{
    take_tick();
    run_commands();
    if (!takeover::active(g.run.launch))
        poll_files(false);
    announce_running();
    const vclock::Next next = decide();
    // During a seek the overlay's text is rebuilt one iteration in thirty.
    static std::uint64_t seek_frames = 0;
    if (next.pace != vclock::Pace::Seek || ++seek_frames % 30 == 0)
        refresh_status();
    return next;
}

void waited(const Step &s, std::uint32_t ticks)
{
    plog("waited: %s took %u ticks at %s:%u", cmd_name(s.cmd), ticks, g.movie.file_of(s).c_str(), s.line);
    emit(fmt("{\"event\":\"waited\",\"file\":%s,\"line\":%u,\"ticks\":%u,\"command\":\"%s\"}", jstr(g.movie.file_of(s)).c_str(), s.line, ticks,
             cmd_name(s.cmd)));
}

void refuse(std::string why)
{
    plog("refused: %s", why.c_str());
    g.run.refusal = std::move(why);
}

void notice(const std::string &what)
{
    plog("%s", what.c_str());
    g.note = what;
    emit(fmt("{\"event\":\"error\",\"file\":\"\",\"line\":0,\"message\":%s}", jstr(what).c_str()));
}

const Status &status()
{
    return g.status;
}

Mode mode()
{
    return g.mode;
}

const Movie &movie()
{
    return g.movie;
}

Run &run()
{
    return g.run;
}

std::uint64_t &engine_tick()
{
    return g.tick;
}

const std::vector<Arrival> &previous_arrivals()
{
    return g.prev_arrivals;
}

} // namespace tas::transport
