// Breakpoints set over the socket.

#include <cstdlib>

#include "text.hpp"
#include "transport_state.hpp"

namespace tas::transport
{

namespace
{

int g_next_id = 1;

// Binds a breakpoint to the first step at or after the place it was asked for.
void bind(Break &b)
{
    const int f = g.movie.find_file(b.file);
    b.step = (f < 0) ? g.movie.steps.size() : g.movie.step_at(f, b.line);
    if (b.step >= g.movie.steps.size())
        b.step = kNoStep;
}

// A breakpoint's fields, without braces. `file` and `line` are the bound step, or the
// place asked for while unbound.
std::string break_json(const Break &b)
{
    const bool bound = b.step != kNoStep;
    const std::string &file = bound ? g.movie.file_of(g.movie.steps[b.step]) : b.file;
    return fmt("\"breakpoint\":%d,\"bound\":%s,\"file\":%s,\"line\":%u,\"asked_file\":%s,\"asked_line\":%u", b.id, bound ? "true" : "false", jstr(file).c_str(),
               bound ? g.movie.steps[b.step].line : b.line, jstr(b.file).c_str(), b.line);
}

} // namespace

bool is_break(std::size_t step)
{
    if (g.movie.steps[step].cmd == Cmd::Breakpoint)
        return true;
    for (const Break &b : g.breaks)
        if (b.step == step)
            return true;
    return false;
}

std::size_t last_breakpoint()
{
    for (std::size_t i = g.movie.steps.size(); i-- > 0;)
        if (is_break(i))
            return i;
    return kNoStep;
}

void bind_breaks()
{
    for (Break &b : g.breaks)
        bind(b);
}

void send_breakpoints()
{
    std::string list;
    for (const Break &b : g.breaks)
        list += (list.empty() ? "{" : ",{") + break_json(b) + "}";
    emit("{\"event\":\"breakpoints\",\"breakpoints\":[" + list + "]}");
}

Reply add_break(const std::string &place)
{
    Break b;
    if (const Reply r = resolve(place, b.step); !r.ok)
        return r;
    split_position(place, b.file, b.line);
    b.file = g.movie.files[static_cast<std::size_t>(g.movie.find_file(b.file))];
    b.id = g_next_id++;
    g.breaks.push_back(b);
    return Reply{true, "," + break_json(b) + fmt(",\"count\":%llu", static_cast<ull>(g.breaks.size()))};
}

Reply remove_break(const std::string &what)
{
    char *end = nullptr;
    const long id = strtol(what.c_str(), &end, 10);
    const bool by_id = *end == '\0';
    std::string file;
    std::uint32_t line = 0;
    if (!by_id && !split_position(what, file, line))
        return fail("expected an id or <file>:<line>, got '" + what + "'");
    if (const int f = g.movie.find_file(file); f >= 0)
        file = g.movie.files[static_cast<std::size_t>(f)];
    const std::size_t removed = std::erase_if(g.breaks, [&](const Break &b) { return by_id ? b.id == id : (same_path(b.file, file) && b.line == line); });
    if (removed == 0)
        return fail("there is no breakpoint '" + what + "'");
    return Reply{true, fmt(",\"removed\":%llu,\"count\":%llu", static_cast<ull>(removed), static_cast<ull>(g.breaks.size()))};
}

} // namespace tas::transport
