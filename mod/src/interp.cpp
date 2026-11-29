#include "interp.hpp"

#include <cmath>

#include "text.hpp"

namespace tas::interp
{
namespace
{

// Counts one tick against a polling step. False when it has used kWaitCap ticks.
bool poll_tick(Cursor &cur)
{
    if (cur.done >= kWaitCap)
        return false;
    ++cur.done;
    ++cur.movie_tick;
    return true;
}

void next_step(Cursor &cur)
{
    ++cur.pc;
    cur.done = 0;
    cur.wait_from = kNoRoom;
}

// While `done` is false, counts a tick against the wait and returns true with `out` set.
// When `done`, reports the wait and returns false.
bool wait_on(bool done, const Step &s, Cursor &cur, Host &host, Result &out)
{
    if (done)
    {
        host.waited(s, cur.done);
        return false;
    }
    out = {poll_tick(cur) ? Outcome::Tick : Outcome::WaitTimeout, nullptr, {}};
    return true;
}

// Why the assert at `s` does not hold. Empty when it does.
std::string check(const Step &s, Host &host)
{
    if (s.cmd == Cmd::AssertRoom)
    {
        const std::uint32_t room = host.room();
        if (room == s.arg)
            return {};
        return (room == kNoRoom) ? fmt("assert room: expected %u, actual none", s.arg) : fmt("assert room: expected %u, actual %u", s.arg, room);
    }
    if (s.cmd == Cmd::AssertPos)
    {
        float x = 0.0f, y = 0.0f;
        if (!host.position(x, y))
            return fmt("assert pos: expected (%.4f, %.4f), actual none", static_cast<double>(s.x), static_cast<double>(s.y));
        if (std::fabs(x - s.x) <= s.tolerance && std::fabs(y - s.y) <= s.tolerance)
            return {};
        return fmt("assert pos: expected (%.4f, %.4f) within %g, actual (%.4f, %.4f)", static_cast<double>(s.x), static_cast<double>(s.y),
                   static_cast<double>(s.tolerance), static_cast<double>(x), static_cast<double>(y));
    }
    const std::uint64_t hash = host.world_hash();
    if (hash == s.hash)
        return {};
    return fmt("assert hash: expected %016llX, actual %016llX", static_cast<unsigned long long>(s.hash), static_cast<unsigned long long>(hash));
}

} // namespace

Result advance(const Movie &movie, Cursor &cur, Host &host, const StopBefore &stop_before)
{
    while (cur.pc < movie.steps.size())
    {
        const Step &s = movie.steps[cur.pc];
        if (cur.done == 0 && stop_before && stop_before(cur.pc))
            return {Outcome::Breakpoint, nullptr, {}};

        switch (s.cmd)
        {
        case Cmd::Input:
        case Cmd::Wait:
            if (s.frames == 0)
                break;
            ++cur.movie_tick;
            if (++cur.done == s.frames)
                next_step(cur);
            return {Outcome::Tick, (s.cmd == Cmd::Input) ? &s : nullptr, {}};

        case Cmd::LoadSave:
            if (!host.run(s))
                return {Outcome::Failed, nullptr, {}};
            next_step(cur);
            return {Outcome::Launch, nullptr, {}};

        case Cmd::WriteSave:
        case Cmd::GotoState:
        case Cmd::Seed:
            if (!host.run(s))
                return {Outcome::Failed, nullptr, {}};
            break;

        case Cmd::WaitRoom:
        {
            const std::uint32_t now = host.room();
            if (cur.done == 0 && cur.wait_from == kNoRoom)
                cur.wait_from = now;
            Result r;
            if (wait_on(now != cur.wait_from && now != kNoRoom && host.room_ready(), s, cur, host, r))
                return r;
            break;
        }

        case Cmd::WaitControl:
        {
            const int control = host.control();
            if (control < 0)
                return {Outcome::Failed, nullptr, {}};
            Result r;
            if (wait_on(control > 0, s, cur, host, r))
                return r;
            break;
        }

        case Cmd::WaitState:
        {
            const std::int32_t state = host.player_state();
            if (state == kNoStateReader)
                return {Outcome::Failed, nullptr, {}};
            Result r;
            if (wait_on(state == static_cast<std::int32_t>(s.arg), s, cur, host, r))
                return r;
            break;
        }

        case Cmd::AssertRoom:
        case Cmd::AssertPos:
        case Cmd::AssertHash:
        {
            std::string why = check(s, host);
            if (!why.empty())
                return {Outcome::Assert, nullptr, std::move(why)};
            break;
        }

        case Cmd::Breakpoint:
            break;

        case Cmd::Stop:
            return {Outcome::Stop, nullptr, {}};
        }
        next_step(cur);
    }
    return {Outcome::End, nullptr, {}};
}

} // namespace tas::interp
