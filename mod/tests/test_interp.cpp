// Steps the interpreter against a fake game, with no game and no display.

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "MinaModEnums.h"
#include "interp.hpp"

namespace
{

using tas::interp::Outcome;

struct FakeGame final : tas::interp::Host
{
    std::uint32_t room_now = 0;
    int control_now = 1;
    bool refuse = false;
    std::int32_t state_now = 0;
    float x = 0.0f, y = 0.0f;
    std::uint64_t hash = 0;
    std::vector<std::string> ran;
    std::vector<std::string> waits;

    std::uint32_t room() override
    {
        return room_now;
    }
    bool room_ready() override
    {
        return true;
    }
    int control() override
    {
        return control_now;
    }
    std::int32_t player_state() override
    {
        return state_now;
    }
    bool position(float &px, float &py) override
    {
        px = x;
        py = y;
        return true;
    }
    std::uint64_t world_hash() override
    {
        return hash;
    }
    bool run(const tas::Step &s) override
    {
        ran.push_back(tas::step_text(s));
        return !refuse;
    }
    void waited(const tas::Step &s, std::uint32_t ticks) override
    {
        waits.push_back(std::string(tas::cmd_name(s.cmd)) + " " + std::to_string(ticks));
    }
};

constexpr std::uint64_t kRight = 1ull << YC_INPUT_DPAD_RIGHT;
constexpr std::uint64_t kLeft = 1ull << YC_INPUT_DPAD_LEFT;

// The buttons latched on each tick until the movie stops, and why it stopped.
struct Played
{
    std::vector<std::uint64_t> pads;
    Outcome end = Outcome::End;
};

Played play(const tas::Movie &m, tas::interp::Cursor &cur, FakeGame &game, const tas::interp::StopBefore &stop = nullptr)
{
    Played p;
    for (;;)
    {
        const tas::interp::Result r = tas::interp::advance(m, cur, game, stop);
        if (r.outcome != Outcome::Tick)
        {
            p.end = r.outcome;
            return p;
        }
        p.pads.push_back((r.input != nullptr) ? r.input->buttons : 0);
    }
}

void an_input_is_latched_for_exactly_its_ticks_from_its_first()
{
    const tas::Movie m = tas::parse("2,R\nwait 1\n3,L\n");
    tas::interp::Cursor cur;
    FakeGame game;
    const Played p = play(m, cur, game);
    assert(p.end == Outcome::End);
    assert((p.pads == std::vector<std::uint64_t>{kRight, kRight, 0, kLeft, kLeft, kLeft}));
    assert(cur.movie_tick == 6);
    assert(cur.pc == m.steps.size());
}

void untimed_commands_run_on_the_way_and_take_no_tick()
{
    const tas::Movie m = tas::parse("seed 7\ngotostate GAMESTATE_HUB\n1,R\nstop\n1,L\n");
    tas::interp::Cursor cur;
    FakeGame game;
    const Played p = play(m, cur, game);
    assert(p.end == Outcome::Stop);
    assert(p.pads.size() == 1 && p.pads[0] == kRight);
    assert((game.ran == std::vector<std::string>{"seed 7", "gotostate GAMESTATE_HUB"}));
    // The cursor stays on the stop, so it stops again.
    assert(m.steps[cur.pc].cmd == tas::Cmd::Stop);
    assert(tas::interp::advance(m, cur, game, nullptr).outcome == Outcome::Stop);
}

void loadsave_hands_the_next_ticks_to_the_launch()
{
    const tas::Movie m = tas::parse("loadsave new\n1,R\n");
    tas::interp::Cursor cur;
    FakeGame game;
    assert(tas::interp::advance(m, cur, game, nullptr).outcome == Outcome::Launch);
    assert(cur.movie_tick == 0 && cur.pc == 1);
    const Played p = play(m, cur, game);
    assert(p.pads.size() == 1 && cur.movie_tick == 1);

    tas::interp::Cursor again;
    game.refuse = true;
    assert(tas::interp::advance(m, again, game, nullptr).outcome == Outcome::Failed);
    assert(again.pc == 0);
}

void waitroom_polls_until_the_room_changes()
{
    const tas::Movie m = tas::parse("waitroom\n1,R\n");
    tas::interp::Cursor cur;
    FakeGame game;
    game.room_now = 3;
    for (int i = 0; i < 5; ++i)
    {
        const tas::interp::Result r = tas::interp::advance(m, cur, game, nullptr);
        assert(r.outcome == Outcome::Tick && r.input == nullptr);
    }
    // The sentinel between rooms is not an arrival.
    game.room_now = tas::interp::kNoRoom;
    assert(tas::interp::advance(m, cur, game, nullptr).outcome == Outcome::Tick);
    assert(cur.pc == 0 && cur.movie_tick == 6);
    game.room_now = 4;
    const tas::interp::Result r = tas::interp::advance(m, cur, game, nullptr);
    assert(r.outcome == Outcome::Tick && r.input != nullptr && r.input->buttons == kRight);
    assert(cur.movie_tick == 7);
    // The wait is reported once, with the ticks it polled.
    assert((game.waits == std::vector<std::string>{"waitroom 6"}));
}

void waitstate_polls_until_the_player_is_in_the_state()
{
    const tas::Movie m = tas::parse("waitstate charging\nwaitcontrol\n1,R\n");
    tas::interp::Cursor cur;
    FakeGame game;
    game.state_now = tas::interp::kNoPlayer;
    assert(tas::interp::advance(m, cur, game, nullptr).outcome == Outcome::Tick);
    game.state_now = 250;
    assert(tas::interp::advance(m, cur, game, nullptr).outcome == Outcome::Tick);
    game.state_now = 252;
    const tas::interp::Result r = tas::interp::advance(m, cur, game, nullptr);
    assert(r.outcome == Outcome::Tick && r.input != nullptr && cur.movie_tick == 3);
    // A wait that was already satisfied reports no ticks.
    assert((game.waits == std::vector<std::string>{"waitstate 2", "waitcontrol 0"}));

    tas::interp::Cursor timed;
    game.state_now = 250;
    assert(play(m, timed, game).end == Outcome::WaitTimeout);

    // A build that cannot read the state refuses the step.
    tas::interp::Cursor refused;
    game.state_now = tas::interp::kNoStateReader;
    assert(tas::interp::advance(m, refused, game, nullptr).outcome == Outcome::Failed);
    assert(refused.pc == 0 && refused.movie_tick == 0);
}

void an_assert_that_fails_stops_on_its_line_and_says_why()
{
    const tas::Movie m = tas::parse("1,R\nassert room 3\nassert pos 10 -20.5 0.01\nassert hash 00000000DEADBEEF\n1,L\n");
    tas::interp::Cursor cur;
    FakeGame game;
    game.room_now = 3;
    game.x = 10.005f;
    game.y = -20.5f;
    game.hash = 0xDEADBEEFull;
    assert(play(m, cur, game).end == Outcome::End && cur.movie_tick == 2);

    const auto fails_at = [&](std::size_t pc, const char *why)
    {
        tas::interp::Cursor c;
        assert(tas::interp::advance(m, c, game, nullptr).outcome == Outcome::Tick);
        const tas::interp::Result r = tas::interp::advance(m, c, game, nullptr);
        assert(r.outcome == Outcome::Assert && c.pc == pc && c.movie_tick == 1);
        if (r.message != why)
            std::printf("got: %s\n", r.message.c_str());
        assert(r.message == why);
    };
    game.room_now = 4;
    fails_at(1, "assert room: expected 3, actual 4");
    game.room_now = tas::interp::kNoRoom;
    fails_at(1, "assert room: expected 3, actual none");
    game.room_now = 3;
    game.x = 10.02f;
    fails_at(2, "assert pos: expected (10.0000, -20.5000) within 0.01, actual (10.0200, -20.5000)");
    game.x = 10.0f;
    game.hash = 1;
    fails_at(3, "assert hash: expected 00000000DEADBEEF, actual 0000000000000001");
}

void a_wait_that_never_ends_times_out()
{
    const tas::Movie m = tas::parse("waitcontrol\n1,R\n");
    tas::interp::Cursor cur;
    FakeGame game;
    game.control_now = 0;
    const Played p = play(m, cur, game);
    assert(p.end == Outcome::WaitTimeout);
    assert(p.pads.size() == tas::interp::kWaitCap);

    // With no control signal the wait is refused before any tick is spent on it.
    tas::interp::Cursor other;
    game.control_now = -1;
    const Played refused = play(m, other, game);
    assert(refused.end == Outcome::Failed && refused.pads.empty() && other.pc == 0);
}

void a_breakpoint_stops_before_the_first_tick_of_its_step()
{
    const tas::Movie m = tas::parse("2,R\n***\n2,L\n");
    tas::interp::Cursor cur;
    FakeGame game;
    const auto at_marks = [&](std::size_t i) { return m.steps[i].cmd == tas::Cmd::Breakpoint; };
    Played p = play(m, cur, game, at_marks);
    assert(p.end == Outcome::Breakpoint);
    assert(p.pads.size() == 2 && cur.pc == 1 && cur.movie_tick == 2);
    // Resuming skips the breakpoint it is standing on.
    p = play(m, cur, game, nullptr);
    assert(p.end == Outcome::End && p.pads.size() == 2 && p.pads[0] == kLeft);

    // A step is only stopped at before its first tick, never part way through.
    tas::interp::Cursor mid;
    assert(tas::interp::advance(m, mid, game, nullptr).outcome == Outcome::Tick);
    assert(tas::interp::advance(m, mid, game, [](std::size_t i) { return i == 0; }).outcome == Outcome::Tick);
}

} // namespace

int main()
{
    an_input_is_latched_for_exactly_its_ticks_from_its_first();
    untimed_commands_run_on_the_way_and_take_no_tick();
    loadsave_hands_the_next_ticks_to_the_launch();
    waitroom_polls_until_the_room_changes();
    waitstate_polls_until_the_player_is_in_the_state();
    an_assert_that_fails_stops_on_its_line_and_says_why();
    a_wait_that_never_ends_times_out();
    a_breakpoint_stops_before_the_first_tick_of_its_step();
    std::puts("test_interp: all checks passed");
    return 0;
}
