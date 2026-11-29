// The recorder's pure parts, with no game: run-length encoding, the written form of a run,
// stick quantisation, splicing into a file, the key map and reading a controller's own state.

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "MinaModEnums.h"
#include "movie.hpp"
#include "record.hpp"

namespace
{

using tas::Pad;
using tas::Step;
namespace record = tas::record;

constexpr std::uint64_t kLeft = 1ull << YC_INPUT_DPAD_LEFT;
constexpr std::uint64_t kA = 1ull << YC_INPUT_BPAD_DOWN;

// The lines a sequence of ticks is written as.
std::string encode(const std::vector<Pad> &ticks)
{
    record::Rle rle;
    std::string out;
    Step closed;
    for (const Pad &p : ticks)
        if (rle.push(p, closed))
            out += tas::step_text(closed) + "\n";
    if (rle.ticks > 0)
        out += tas::step_text(record::step(rle.pad, rle.ticks)) + "\n";
    return out;
}

void runs_become_lines()
{
    const Pad none{}, left{kLeft}, both{kLeft | kA}, stick{0, -32768, 8192, 0, 0};
    assert(encode({}).empty());
    assert(encode({none}) == "wait 1\n");
    assert(encode({left, left, left}) == "3,L\n");
    assert(encode({none, none, left, both, both, left, none, stick, stick}) == "wait 2\n1,L\n2,L,A\n1,L\nwait 1\n2,S:-32768:8192\n");
}

void lines_round_trip()
{
    const Pad pads[] = {{}, {kLeft}, {kLeft | kA}, {1ull << YC_INPUT_R2, 0, 0, 12288, -32768}, {1ull << YC_INPUT_RSTICK_RIGHT, 32767, 0, 0, 0}};
    std::string text;
    std::vector<Step> want;
    std::uint32_t n = 1;
    for (const Pad &p : pads)
    {
        want.push_back(record::step(p, n++));
        text += tas::step_text(want.back()) + "\n";
    }
    const tas::Movie m = tas::parse(text);
    assert(m.ok() && m.steps.size() == want.size());
    for (std::size_t i = 0; i < want.size(); ++i)
        assert(tas::same_step(m.steps[i], want[i]));
}

void sticks_snap()
{
    assert(record::quantise(0) == 0 && record::quantise(7999) == 0 && record::quantise(-7999) == 0);
    assert(record::quantise(8000) == 8192 && record::quantise(-8000) == -8192);
    assert(record::quantise(10239) == 8192 && record::quantise(10240) == 12288);
    assert(record::quantise(32767) == 32767 && record::quantise(-32768) == -32768 && record::quantise(31000) == 32767);
    // A value already on the grid stays where it is.
    for (int v = -32768; v <= 32767; ++v)
    {
        const std::int16_t q = record::quantise(static_cast<std::int16_t>(v));
        assert(record::quantise(q) == q);
    }
}

void splices()
{
    const std::string movie = "loadsave new\nwait 5\n  stop\n";
    assert(record::splice(movie, 3, "# c\n2,L\n") == "loadsave new\nwait 5\n# c\n2,L\n  stop\n");
    assert(record::splice(movie, 1, "1\n") == "1\nloadsave new\nwait 5\n  stop\n");
    // At the end: line 0, a line past the last, and a file with no final line end.
    assert(record::splice(movie, 0, "2,L\n") == movie + "2,L\n");
    assert(record::splice(movie, 9, "2,L\n") == movie + "2,L\n");
    assert(record::splice("wait 5", 0, "2,L\n") == "wait 5\n2,L\n");
    assert(record::splice("", 0, "2,L\n") == "2,L\n");
    // A file with CRLF line ends gets them.
    assert(record::splice("wait 5\r\nstop\r\n", 2, "2,L\n") == "wait 5\r\n2,L\r\nstop\r\n");
    // The spliced file is the old movie with the new step in front of its stop.
    const tas::Movie m = tas::parse(record::splice(movie, 3, "# c\n2,L\n"));
    assert(m.ok() && m.steps.size() == 4 && m.steps[2].buttons == kLeft && m.steps[3].cmd == tas::Cmd::Stop && m.steps[3].line == 5);
}

void keys()
{
    const auto down = [](std::initializer_list<int> held)
    {
        std::uint32_t mask[record::kKeyWords] = {};
        for (const int k : held)
            mask[k / 32] |= 1u << (k % 32);
        return record::buttons(mask);
    };
    // The game's default layout.
    assert(down({}) == 0);
    assert(down({YC_KEY_A}) == kLeft && down({YC_KEY_LEFT}) == kLeft && down({YC_KEY_A, YC_KEY_LEFT}) == kLeft);
    assert(down({YC_KEY_W, YC_KEY_SPACE}) == ((1ull << YC_INPUT_DPAD_UP) | kA));
    assert(down({YC_KEY_J}) == 1ull << YC_INPUT_BPAD_LEFT && down({YC_KEY_K}) == 1ull << YC_INPUT_BPAD_RIGHT && down({YC_KEY_L}) == 1ull << YC_INPUT_BPAD_UP);
    assert(down({YC_KEY_RETURN}) == 1ull << YC_INPUT_START && down({YC_KEY_E}) == 1ull << YC_INPUT_SELECT);
    assert(down({YC_KEY_F5, YC_KEY_F9, YC_KEY_Z}) == 0);

    std::string why;
    assert(record::bind_key("z", "A", why) && down({YC_KEY_Z}) == kA);
    assert(record::bind_key("Z", "none", why) && down({YC_KEY_Z}) == 0);
    assert(record::bind_key("j", "", why) && down({YC_KEY_J}) == 0);
    assert(record::bind_key("69", "l1", why) && down({YC_KEY_Z}) == 1ull << YC_INPUT_L1);
    assert(record::bind_key("5", "R1", why) && down({YC_KEY_5}) == 1ull << YC_INPUT_R1);
    assert(!record::bind_key("NOPE", "A", why) && why == "unknown key 'NOPE'");
    assert(!record::bind_key("137", "A", why));
    assert(!record::bind_key("Z", "NOPE", why) && why == "unknown button 'NOPE'");
}

// The raw state holds what the mod wrote the tick before, edited by the controller's events.
void a_controller_is_told_from_the_mods_own_writes()
{
    const std::uint64_t x = 1ull << YC_INPUT_BPAD_LEFT;
    // A movie's last tick wrote left and a stick, and nothing was touched since.
    const Pad movie{kLeft, -32768, 0, 0, 0};
    Pad real = record::real_pad(movie, movie, Pad{});
    assert(real.buttons == 0 && real.lx == 0);
    // A press and a stick movement since then are the controller's.
    real = record::real_pad(Pad{kLeft | kA, -32768, 20000, 0, 0}, movie, Pad{});
    assert(real.buttons == kA && real.lx == 0 && real.ly == 20000);
    // The mod then wrote that with a key's button added and the stick snapped. Nothing moved.
    const Pad wrote{kA | x, 0, 20480, 0, 0};
    Pad next = record::real_pad(wrote, wrote, real);
    assert(next.buttons == kA && next.ly == 20000);
    // The controller's button is released, which clears its bit and leaves the key's.
    next = record::real_pad(Pad{x, 0, 20480, 0, 0}, wrote, real);
    assert(next.buttons == 0 && next.ly == 20000);
    // The stick comes back to rest.
    next = record::real_pad(Pad{kA | x, 0, 0, 0, 0}, wrote, real);
    assert(next.buttons == kA && next.ly == 0);
}

} // namespace

int main()
{
    runs_become_lines();
    lines_round_trip();
    sticks_snap();
    splices();
    keys();
    a_controller_is_told_from_the_mods_own_writes();
    std::puts("test_record: all checks passed");
    return 0;
}
