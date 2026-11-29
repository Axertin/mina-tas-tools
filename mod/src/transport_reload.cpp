// Loading a movie, and following its files as they change on disk.

#include <chrono>

#include "log.hpp"
#include "probes.hpp"
#include "text.hpp"
#include "transport_state.hpp"

namespace tas::transport
{
namespace
{

constexpr double kPollMs = 250.0;

struct Watched
{
    std::string path;
    std::uint64_t stamp = 0;
};
std::vector<Watched> g_watched;

// Watches the root movie, every file `next` reads and every file the loaded movie reads.
void watch_files(const Movie &next)
{
    std::vector<Watched> now;
    const auto add = [&](const std::string &path)
    {
        for (const Watched &w : now)
            if (same_path(w.path, path))
                return;
        now.push_back(Watched{path, file_stamp(path)});
    };
    add(g.path);
    for (const std::string &f : next.files)
        add(f);
    for (const std::string &f : g.movie.files)
        add(f);
    g_watched = std::move(now);
}

// Errors that stop a parsed movie from being played. Empty if it can be.
std::vector<std::string> refusals(const Movie &m)
{
    if (!m.ok())
        return m.errors;
    const std::uint32_t rev = probes::revision();
    if (m.revision != 0 && rev != 0 && m.revision != rev)
        return {fmt("%s:1: the movie names game revision %u and this is %u", m.files[0].c_str(), m.revision, rev)};
    return {};
}

// `taken` is false when the new movie was refused.
void reloaded(bool taken, bool restarted, std::size_t first, const char *message)
{
    plog("reload: %s (first changed step %llu, cursor at step %llu)", message, static_cast<ull>(first), static_cast<ull>(g.run.cursor.pc));
    g.note = std::string("reload: ") + message;
    emit(fmt("{\"event\":\"reloaded\",\"movie\":%s,\"restarted\":%s,\"first_changed_step\":%llu,\"state\":\"%s\",\"message\":%s}", jstr(g.path).c_str(),
             restarted ? "true" : "false", static_cast<ull>(first), mode_name(g.mode), jstr(message).c_str()));
    if (taken)
        send_breakpoints();
}

// True for a hold that steps added at the cursor carry on from.
bool held_at_the_end()
{
    return g.mode == Mode::Held && (g.reason == "end" || g.reason == "stop" || g.reason.rfind("assert", 0) == 0);
}

// Replaces the running movie with a freshly parsed one. A change ahead of the cursor
// restarts nothing. A change behind it replays from the top to where the cursor was.
void adopt(Movie next)
{
    if (g.mode == Mode::NoMovie)
    {
        set_movie(std::move(next));
        g.prev_arrivals.clear();
        restart();
        say_hello();
        reloaded(true, true, 0, "loaded");
        return;
    }
    const std::size_t first = first_difference(g.movie, next);
    const interp::Cursor &c = g.run.cursor;
    if (first > c.pc || (first == c.pc && c.done == 0))
    {
        const bool more = first < next.steps.size();
        set_movie(std::move(next));
        forget_arrivals_from(first);
        if (more && held_at_the_end())
        {
            g.mode = Mode::Playing;
            g.target = Target{};
            g.reason.clear();
            reloaded(true, false, first, "the change is ahead of the cursor, playing on into it");
        }
        else
        {
            reloaded(true, false, first, "the change is ahead of the cursor, nothing restarted");
        }
        return;
    }
    if (!rebuilds_world(next))
    {
        reloaded(false, false, first, "refused: the change is behind the cursor and the movie does not begin with loadsave, so it cannot be replayed to here");
        return;
    }
    const std::uint64_t tick = (c.movie_tick < next.total_ticks()) ? c.movie_tick : next.total_ticks();
    set_movie(std::move(next));
    forget_arrivals_from(first);
    restart(tick);
    reloaded(true, true, first, "the change is behind the cursor, restarted");
}

// Parses the root movie from disk. False if it cannot be played. Each error is sent.
bool reparse(Movie &next)
{
    if (g.path.empty())
        return false;
    // A loaded movie outlives its file.
    if (!g.movie.steps.empty() && file_stamp(g.path) == 0)
        return false;
    next = parse_file(g.path);
    watch_files(next);
    g.errors = refusals(next);
    if (g.errors.empty())
        return true;
    plog("reload: %llu errors%s", static_cast<ull>(g.errors.size()), g.movie.steps.empty() ? "" : ", keeping the movie that is loaded");
    for (const std::string &e : g.errors)
    {
        plog("  %s", e.c_str());
        send_error(e);
    }
    return false;
}

} // namespace

bool disk_changed()
{
    for (const Watched &w : g_watched)
        if (file_stamp(w.path) != w.stamp)
            return true;
    return false;
}

void forget_stamps()
{
    for (Watched &w : g_watched)
        w.stamp = 0;
}

void restamp(const std::string &path)
{
    for (Watched &w : g_watched)
        if (same_path(w.path, path))
            w.stamp = file_stamp(path);
}

void poll_files(bool force)
{
    using clock = std::chrono::steady_clock;
    static clock::time_point last;
    const clock::time_point now = clock::now();
    if (g.path.empty() || (!force && std::chrono::duration<double, std::milli>(now - last).count() < kPollMs))
        return;
    last = now;

    bool changed = force;
    for (Watched &w : g_watched)
    {
        const std::uint64_t stamp = file_stamp(w.path);
        changed = changed || stamp != w.stamp;
        w.stamp = stamp;
    }
    // An edit ends a recording. The take's open run is not written into the edited file.
    if (changed && g.take.on)
    {
        g.take.stale = true;
        end_take();
    }
    Movie next;
    if (changed && reparse(next))
        adopt(std::move(next));
}

Reply reload_and_restart()
{
    Movie next;
    bool changed = false;
    std::size_t first = 0;
    if (reparse(next))
    {
        first = first_difference(g.movie, next);
        changed = first != g.movie.steps.size() || first != next.steps.size();
        set_movie(std::move(next));
        if (changed)
            forget_arrivals_from(first);
    }
    if (g.movie.steps.empty())
        return fail(g.errors.empty() ? "no movie is loaded" : "the movie has errors: " + g.errors[0]);
    restart();
    if (changed)
        reloaded(true, true, first, "restarted with the movie as it is on disk");
    return Reply{true, fmt(",\"state\":\"%s\"", mode_name(g.mode))};
}

Reply load(const std::string &named)
{
    const std::string path = absolute_path(named);
    Movie next = parse_file(path);
    const std::vector<std::string> errors = refusals(next);
    if (!errors.empty())
    {
        for (const std::string &e : errors)
            send_error(e);
        return fail(fmt("%llu errors, the first is %s", static_cast<ull>(errors.size()), errors[0].c_str()));
    }
    g.path = path;
    g.errors.clear();
    watch_files(next);
    set_movie(std::move(next));
    g.run.arrivals.clear();
    g.prev_arrivals.clear();
    restart();
    say_hello();
    send_breakpoints();
    return Reply{true, fmt(",\"movie\":%s,\"state\":\"%s\"", jstr(g.path).c_str(), mode_name(g.mode))};
}

} // namespace tas::transport
