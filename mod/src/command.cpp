#include "command.hpp"

#include <cerrno>
#include <cstdlib>
#include <vector>

namespace tas
{
namespace
{

// A whole number in [lo, hi] with nothing after it.
bool whole(const std::string &s, long long lo, long long hi, long long &out)
{
    if (s.empty())
        return false;
    char *end = nullptr;
    errno = 0;
    const long long v = std::strtoll(s.c_str(), &end, 10);
    if (errno != 0 || *end != '\0' || v < lo || v > hi)
        return false;
    out = v;
    return true;
}

} // namespace

Command parse_command(const std::string &line)
{
    Command c;
    c.verb = "?";
    // Words, and where each starts.
    std::vector<std::string> w;
    std::vector<std::size_t> at;
    for (std::size_t i = 0; i < line.size();)
    {
        const std::size_t end = line.find(' ', i);
        if (end != i)
        {
            w.push_back(line.substr(i, end - i));
            at.push_back(i);
        }
        if (end == std::string::npos)
            break;
        i = end + 1;
    }
    if (!w.empty() && w[0][0] == '@')
    {
        c.id = w[0].substr(1);
        w.erase(w.begin());
        at.erase(at.begin());
    }
    const auto bad = [&](const char *why)
    {
        c.kind = Command::Bad;
        c.text = why;
        return c;
    };
    if (w.empty())
        return bad("empty command");
    const std::string &verb = c.verb = w[0];
    const std::string arg = (w.size() > 1) ? w[1] : std::string();
    // A path may contain spaces, so it is everything after the verb.
    const std::string rest = (w.size() > 1) ? line.substr(at[1]) : std::string();

    if (verb == "play")
        c.kind = Command::Play;
    else if (verb == "pause")
        c.kind = Command::Pause;
    else if (verb == "restart")
        c.kind = Command::Restart;
    else if (verb == "status")
        c.kind = Command::GetStatus;
    else if (verb == "labels")
        c.kind = Command::Labels;
    else if (verb == "step")
    {
        c.kind = Command::Step;
        c.n = 1;
        if (!arg.empty() && (!whole(arg, -kMaxStepTicks, kMaxStepTicks, c.n) || c.n == 0))
            return bad("step wants a whole number of ticks other than 0, at most a billion either way");
    }
    else if (verb == "seek")
    {
        if (arg == "tick" && w.size() > 2)
        {
            c.kind = Command::SeekTick;
            if (!whole(w[2], 0, 0x7FFFFFFFFFFFFFFFll, c.n))
                return bad("seek tick wants a movie tick, zero or more");
        }
        else if (arg == "end")
            c.kind = Command::SeekEnd;
        else if (arg == "label" && w.size() == 3)
        {
            c.kind = Command::SeekLabel;
            c.text = w[2];
        }
        else if (!rest.empty() && arg != "tick" && arg != "label" && arg[0] != '#')
        {
            c.kind = Command::SeekLine;
            c.text = rest;
        }
        else
            return bad("seek wants tick <n>, <file>:<line>, label <name> or end");
    }
    else if (verb == "break" || verb == "unbreak")
    {
        if (rest.empty())
            return bad((verb == "break") ? "break wants <file>:<line>" : "unbreak wants an id, <file>:<line> or all");
        c.kind = (verb == "break") ? Command::BreakAt : (rest == "all") ? Command::UnbreakAll : Command::Unbreak;
        c.text = rest;
    }
    else if (verb == "rate")
    {
        c.kind = Command::Rate;
        char *end = nullptr;
        c.x = std::strtod(arg.c_str(), &end);
        if (arg.empty() || *end != '\0' || !(c.x >= 0.1 && c.x <= 8.0))
            return bad("rate wants a number from 0.1 to 8");
    }
    else if (verb == "watch")
    {
        if (arg != "on" && arg != "off")
            return bad("watch wants on or off");
        c.kind = Command::Watch;
        c.n = (arg == "on") ? 1 : 0;
    }
    else if (verb == "record")
    {
        if (!arg.empty() && arg != "on" && arg != "off")
            return bad("record wants on, off or nothing");
        c.kind = Command::Record;
        c.n = (arg == "off") ? 0 : 1;
    }
    else if (verb == "load")
    {
        if (rest.empty())
            return bad("load wants a path");
        c.kind = Command::Load;
        c.text = rest;
    }
    else if (verb == "hashdump")
    {
        if (rest.empty())
            return bad("hashdump wants a path");
        c.kind = Command::HashDump;
        c.text = rest;
    }
    else
        return bad("unknown command. The commands are load play pause step seek restart record break unbreak rate watch status labels hashdump, each "
                   "optionally after an @<id> word");
    return c;
}

} // namespace tas
