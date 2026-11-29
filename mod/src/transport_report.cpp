// What the transport tells its clients and the overlay about itself.

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

#include "MinaModAPI.h"
#include "probes.hpp"
#include "telemetry.hpp"
#include "text.hpp"
#include "transport_state.hpp"
#include "verify.hpp"

namespace tas::transport
{
namespace
{

constexpr int kProtocol = 2;

// The step at the cursor, or the last one when the cursor is past the end.
const Step *step_here()
{
    if (g.movie.steps.empty())
        return nullptr;
    const std::size_t pc = g.run.cursor.pc;
    return &g.movie.steps[(pc < g.movie.steps.size()) ? pc : g.movie.steps.size() - 1];
}

// The mode in words, with a seek's target and progress.
std::string state_text()
{
    const interp::Cursor &c = g.run.cursor;
    const Target &t = g.target;
    switch (g.mode)
    {
    case Mode::Seeking:
        if (t.step != kNoStep)
            return fmt("seeking to %s:%u, step %llu of %llu", std::filesystem::path(g.movie.file_of(g.movie.steps[t.step])).filename().string().c_str(),
                       g.movie.steps[t.step].line, static_cast<ull>(c.pc), static_cast<ull>(t.step));
        if (t.tick != kNever)
            return fmt("seeking to movie tick %llu, %llu%%", static_cast<ull>(t.tick), static_cast<ull>((t.tick > 0) ? 100 * c.movie_tick / t.tick : 100));
        return "fast forward to the end";
    case Mode::NoMovie:
        return "no movie";
    case Mode::Paused:
        return g.take.on ? "paused, recording" : "paused";
    default:
        return mode_name(g.mode);
    }
}

} // namespace

const char *mode_name(Mode m)
{
    switch (m)
    {
    case Mode::NoMovie:
        return "nomovie";
    case Mode::Playing:
        return "playing";
    case Mode::Seeking:
        return "seeking";
    case Mode::Recording:
        return "recording";
    case Mode::Paused:
        return "paused";
    case Mode::Held:
        return "held";
    }
    return "";
}

std::string file_here()
{
    const Step *s = step_here();
    return (s != nullptr) ? g.movie.file_of(*s) : g.path;
}

std::uint32_t line_here()
{
    const Step *s = step_here();
    return (s != nullptr) ? s->line : 0;
}

Where where()
{
    Where w;
    const std::uint32_t room = (g.mm->GetRoomIndex != nullptr) ? g.mm->GetRoomIndex() : interp::kNoRoom;
    w.room = (room == interp::kNoRoom) ? -1 : static_cast<int>(room);
    if (const float *rc = probes::room_clock())
        w.room_clock = static_cast<double>(*rc);
    if (g.mm->PlayerGetPos != nullptr)
        g.mm->PlayerGetPos(&w.x, &w.y);
    w.hash = verify::fingerprint();
    return w;
}

std::string position_json(const Where &w)
{
    return fmt("\"file\":%s,\"line\":%u,\"tick\":%llu,\"movie_tick\":%llu,\"room\":%d,\"room_clock\":%.6f,\"x\":%.4f,\"y\":%.4f,\"hash\":\"%016llX\","
               "\"recording\":%s",
               jstr(file_here()).c_str(), line_here(), static_cast<ull>(g.tick), static_cast<ull>(g.run.cursor.movie_tick), w.room, w.room_clock,
               static_cast<double>(w.x), static_cast<double>(w.y), static_cast<ull>(w.hash), g.take.on ? "true" : "false");
}

void say_hello()
{
    telemetry::set_hello(fmt("{\"event\":\"hello\",\"protocol\":%d,\"revision\":%u,\"movie\":%s}", kProtocol, probes::revision(), jstr(g.path).c_str()));
}

void send_error(const std::string &e)
{
    std::string file = e, message;
    unsigned line = 0;
    for (std::size_t colon = e.find(':'); colon != std::string::npos; colon = e.find(':', colon + 1))
    {
        char *end = nullptr;
        const unsigned long n = strtoul(e.c_str() + colon + 1, &end, 10);
        if (end != e.c_str() + colon + 1 && end[0] == ':' && end[1] == ' ')
        {
            file = e.substr(0, colon);
            line = static_cast<unsigned>(n);
            message = end + 2;
            break;
        }
    }
    // No line number: the error is about the whole file.
    if (message.empty())
    {
        const std::size_t colon = e.rfind(": ");
        file = (colon != std::string::npos) ? e.substr(0, colon) : g.path;
        message = (colon != std::string::npos) ? e.substr(colon + 2) : e;
    }
    emit(fmt("{\"event\":\"error\",\"file\":%s,\"line\":%u,\"message\":%s}", jstr(file).c_str(), line, jstr(message).c_str()));
}

void send_running()
{
    const Target &t = g.target;
    std::string target;
    if (g.mode == Mode::Seeking && t.step != kNoStep)
    {
        const Step &s = g.movie.steps[t.step];
        target = fmt(",\"target\":{\"file\":%s,\"line\":%u}", jstr(g.movie.file_of(s)).c_str(), s.line);
    }
    else if (g.mode == Mode::Seeking && t.tick != kNever)
        target = fmt(",\"target\":{\"tick\":%llu}", static_cast<ull>(t.tick));
    else if (g.mode == Mode::Seeking)
        target = ",\"target\":{\"end\":true}";
    emit(fmt("{\"event\":\"running\",\"state\":\"%s\"%s}", mode_name(g.mode), target.c_str()));
}

Reply status_reply()
{
    return Reply{true, fmt(",\"state\":\"%s\",\"reason\":%s,\"movie\":%s,\"rate\":%.3f,\"errors\":%llu,%s", mode_name(g.mode), jstr(g.reason).c_str(),
                           jstr(g.path).c_str(), g.rate, static_cast<ull>(g.errors.size()), position_json(where()).c_str())};
}

Reply labels_reply()
{
    std::string list;
    for (const Label &l : g.movie.labels)
        list += fmt("%s{\"name\":%s,\"file\":%s,\"line\":%u}", list.empty() ? "" : ",", jstr(l.name).c_str(), jstr(g.movie.files[l.file]).c_str(), l.line);
    return Reply{true, ",\"labels\":[" + list + "]"};
}

Reply hashdump(const std::string &named)
{
    const std::string path = absolute_path(named);
    std::string lines;
    std::size_t nodes = 0;
    const std::uint64_t hash = verify::fingerprint(lines, nodes);
    const Where w = where();
#ifdef _WIN32
    const char *platform = "windows";
#else
    const char *platform = "linux";
#endif
    const std::string head =
        fmt("# revision=%u platform=%s tick=%llu movie_tick=%llu room=%d room_clock=%.6f nodes=%llu hash=%016llX\n", probes::revision(), platform,
            static_cast<ull>(g.tick), static_cast<ull>(g.run.cursor.movie_tick), w.room, w.room_clock, static_cast<ull>(nodes), static_cast<ull>(hash));
    std::FILE *fp = std::fopen(path.c_str(), "wb");
    if (fp == nullptr)
        return fail(fmt("cannot write %s: errno %d", path.c_str(), errno));
    const bool ok = std::fwrite(head.data(), 1, head.size(), fp) == head.size() && std::fwrite(lines.data(), 1, lines.size(), fp) == lines.size();
    if (std::fclose(fp) != 0 || !ok)
        return fail("could not finish writing " + path);
    return Reply{true, fmt(",\"path\":%s,\"nodes\":%llu,\"hash\":\"%016llX\"", jstr(path).c_str(), static_cast<ull>(nodes), static_cast<ull>(hash))};
}

void refresh_status()
{
    Status &st = g.status;
    const interp::Cursor &c = g.run.cursor;
    st.mode = g.mode;
    st.state = state_text();
    st.tick = g.tick;
    st.movie_tick = c.movie_tick;
    st.rate = g.rate;
    st.reason = g.reason;
    st.note = g.note;
    st.errors = g.errors;
    st.pc = c.pc;
    st.steps = g.movie.steps.size();
    st.file = file_here();
    st.line = line_here();

    st.upcoming.clear();
    for (std::size_t i = c.pc; i < g.movie.steps.size() && st.upcoming.size() < 6; ++i)
    {
        const Step &s = g.movie.steps[i];
        st.upcoming.push_back(
            fmt("%s%4u  %s%s", (i == c.pc) ? ">" : " ", s.line, step_text(s).c_str(), (i != c.pc && is_break(i) && s.cmd != Cmd::Breakpoint) ? "  ***" : ""));
    }

    st.remaining = 0;
    st.pad = Pad{};
    if (c.pc < g.movie.steps.size())
    {
        const Step &s = g.movie.steps[c.pc];
        if (s.cmd == Cmd::Input || s.cmd == Cmd::Wait)
            st.remaining = s.frames - c.done;
        if (s.cmd == Cmd::Input)
            st.pad = Pad{s.buttons, s.lx, s.ly, s.rx, s.ry};
    }

    st.recording = g.take.on;
    st.recorded = g.take.lines;
    if (g.take.on)
    {
        st.pad = g.take.rle.pad;
        if (g.take.rle.ticks > 0)
            st.recorded.push_back(step_text(record::step(g.take.rle.pad, g.take.rle.ticks)));
    }
}

} // namespace tas::transport
