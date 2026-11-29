// Recording: a take's ticks, run-length encoded and written into the movie file as each run
// closes.

#include <algorithm>
#include <fstream>

#include "log.hpp"
#include "probes.hpp"
#include "text.hpp"
#include "transport_state.hpp"

namespace tas::transport
{

namespace
{

// The file a recorded step goes into: the one holding the `stop` the cursor is on, else the root.
const std::string &record_target()
{
    const std::size_t pc = g.run.cursor.pc;
    return (pc < g.movie.steps.size() && g.movie.steps[pc].file != 0) ? g.movie.file_of(g.movie.steps[pc]) : g.path;
}

// Why a line written into `target` before the cursor did not parse as the next step of
// the run.
std::string why_not_next(const std::string &target)
{
    const auto reads = std::count_if(g.movie.files.begin(), g.movie.files.end(), [&](const std::string &f) { return same_path(f, target); });
    if (reads > 1)
        return "the stop the run is held on is in " + target + ", which the movie reads more than once, so a line written there would be played more than once";
    return "a line written in front of the stop the run is held on would not be the step that follows the run, as inside a repeat block";
}

// Writes a recorded step before the `stop` the cursor is on, in the file that holds it, or
// at the end of the root movie when the cursor is past the last step. Then takes the reparsed
// movie and moves the cursor past the step. Nothing is written unless the result parses to
// the loaded movie plus that one step at the cursor. Returns empty on success, else the
// reason. `dry` only checks.
std::string commit(const Step &s, bool dry)
{
    const std::size_t pc = g.run.cursor.pc;
    const bool at_stop = pc < g.movie.steps.size();
    const std::string target = record_target();
    if (g.take.stale || disk_changed())
        return "the movie changed on disk";
    const std::string disk = read_file(target);
    // A file stamp can be as coarse as a second and miss an edit saved in the same second as
    // the take's last write, so the text is compared too.
    if (g.take.marked && disk != g.take.text)
    {
        forget_stamps();
        return "the movie changed on disk";
    }
    std::string lines = step_text(s) + "\n";
    if (!g.take.marked)
        lines = fmt("# recorded from movie tick %llu\n", static_cast<ull>(g.take.began)) + lines;
    const std::string text = record::splice(disk, at_stop ? g.movie.steps[pc].line : 0, lines);
    Movie next = parse_file(g.path, target, text);
    if (!next.ok() || next.steps.size() != g.movie.steps.size() + 1 || first_difference(g.movie, next) != pc || !same_step(next.steps[pc], s))
        return why_not_next(target);
    if (dry)
        return {};
    std::ofstream f(target, std::ios::binary);
    f.write(text.data(), static_cast<std::streamsize>(text.size())).flush();
    if (!f)
        return "cannot write " + target;
    f.close();
    // Only the written file is restamped, so an edit to another file still shows.
    restamp(target);
    set_movie(std::move(next));
    ++g.run.cursor.pc;
    g.take.marked = true;
    g.take.text = text;
    return {};
}

// Puts a step in the loaded movie at the cursor without writing it. Moves the cursor past it.
void keep_in_memory(const Step &s)
{
    const std::size_t pc = g.run.cursor.pc;
    Step kept = s;
    if (!g.movie.steps.empty())
    {
        const Step &here = g.movie.steps[std::min(pc, g.movie.steps.size() - 1)];
        kept.line = here.line;
        kept.file = here.file;
    }
    g.movie.steps.insert(g.movie.steps.begin() + static_cast<std::ptrdiff_t>(pc), kept);
    for (Label &l : g.movie.labels)
        if (l.step > pc)
            ++l.step;
    bind_breaks();
    ++g.run.cursor.pc;
}

// Puts a recorded step in the file. If the file cannot take it, the step goes into the
// loaded movie only and the take is stale. The loaded movie then still matches what ran.
bool put(const Step &s)
{
    const std::string why = commit(s, false);
    if (why.empty())
    {
        g.take.lines.push_back(step_text(s));
        if (g.take.lines.size() > 5)
            g.take.lines.erase(g.take.lines.begin());
        return true;
    }
    g.take.stale = true;
    keep_in_memory(s);
    notice(fmt("recording: %s, so the last %u ticks ran and are not in the file", why.c_str(), s.frames));
    return false;
}

} // namespace

void close_take()
{
    if (!g.take.on)
        return;
    g.take.on = false;
    if (g.take.rle.ticks > 0)
        put(record::step(g.take.rle.pad, g.take.rle.ticks));
    plog("recording: ended at movie tick %llu, having begun at %llu", static_cast<ull>(g.run.cursor.movie_tick), static_cast<ull>(g.take.began));
}

void end_take()
{
    if (!g.take.on)
        return;
    close_take();
    stop(Mode::Held, (g.run.cursor.pc < g.movie.steps.size()) ? "stop" : "end");
}

void take_tick()
{
    if (!g.run.recorded)
        return;
    g.run.recorded = false;
    Step closed;
    if (g.take.on && g.take.rle.push(g.run.pad, closed) && !put(closed))
        end_take();
}

Reply set_recording(bool on)
{
    if (!on)
    {
        if (!g.take.on)
            return fail("not recording");
        end_take();
        return Reply{};
    }
    if (g.take.on)
        return fail("already recording. Play or step runs it, and record off ends it");
    if (g.mode != Mode::Held || (g.reason != "stop" && g.reason != "end"))
        return fail("a recording starts from a hold at the end of the movie. Seek to the end (F12, or seek end), or put a stop line where the "
                    "recording should take over");
    g.take = Take{};
    g.take.began = g.run.cursor.movie_tick;
    // A one-tick wait stands in for the first line, to check the file can take one.
    Step probe;
    probe.cmd = Cmd::Wait;
    probe.frames = 1;
    if (const std::string why = commit(probe, true); !why.empty())
        return fail("cannot record here: " + why);
    // What is recorded replaces the last pass's arrivals from here on.
    forget_arrivals_from(g.run.cursor.pc);
    g.take.on = true;
    plog("recording: from movie tick %llu into %s", static_cast<ull>(g.take.began), record_target().c_str());
    if (probes::keys() == nullptr)
        notice("recording: the game's key array was not found, so keys are not recorded and only a controller is");
    // A recording starts paused. Play or a step runs it.
    stop(Mode::Paused, "record");
    return Reply{};
}

} // namespace tas::transport
