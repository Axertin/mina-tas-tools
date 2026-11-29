#pragma once

#include <cstdint>
#include <string>

#include "movie.hpp"

// The parts of recording that touch neither the game nor the disk, so a host test drives them.
// The transport owns the take and the file.
namespace tas::record
{

// The keyboard bitmap is five words, one bit per YC_KEY index.
constexpr int kKeyWords = 5;
constexpr int kKeyCount = 137;

// A stick axis inside the dead zone reads as 0. Outside it snaps to the nearest multiple of
// the grid, so a held stick gives runs of equal ticks.
constexpr int kDeadZone = 8000;
constexpr int kGrid = 4096;
std::int16_t quantise(std::int16_t v);

// What the controller itself holds. The hook's context is raw state that controller events
// edit in place, so it still holds what the mod wrote last tick. `wrote` is that value and
// `before` is what this function returned last tick. A button is the controller's if it was
// and still is set, or is set where the mod wrote none. An axis is the controller's once it
// differs from what the mod wrote.
Pad real_pad(const Pad &raw, const Pad &wrote, const Pad &before);

// The step for a run of equal ticks: `wait N` for a neutral pad, else an input line.
Step step(const Pad &pad, std::uint32_t ticks);

// Run-length encodes ticks. push() returns true when the tick ended a run and puts that run
// in `closed`. The open run is `pad` for `ticks`.
struct Rle
{
    Pad pad;
    std::uint32_t ticks = 0;
    bool push(const Pad &p, Step &closed);
};

// `text` with `lines` inserted before line `before_line` (1-based), or appended when that is
// 0 or past the last line. Each of `lines` ends in \n and is written with the line ending
// `text` uses.
std::string splice(const std::string &text, std::uint32_t before_line, const std::string &lines);

// Maps a key to a pad button, or to none when `button` is empty or "none". `key` is a YC_KEY
// name without the prefix, or a key index. False with `why` set when either is unknown.
bool bind_key(const std::string &key, const std::string &button, std::string &why);

// The pad buttons the keys in a keysDown bitmap are mapped to.
std::uint64_t buttons(const std::uint32_t *keys_down);

} // namespace tas::record
