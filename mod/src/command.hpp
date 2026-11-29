#pragma once

#include <string>

// One socket line or hotkey, as the transport applies it. The parser touches nothing else,
// so a host test drives it.
namespace tas
{

struct Command
{
    enum Kind
    {
        Bad,
        Play,
        Pause,
        Toggle,
        Step,
        SeekTick,
        SeekLine,
        SeekLabel,
        SeekRoom,
        SeekEnd,
        FastToggle,
        Restart,
        Record,
        RecordToggle,
        Overlay,
        BreakAt,
        Unbreak,
        UnbreakAll,
        Rate,
        Watch,
        Load,
        GetStatus,
        Labels,
        HashDump,
    };
    Kind kind = Bad;
    int client = 0;           // 0 for a hotkey
    std::string verb = "key"; // what the reply names
    std::string id;           // the token the reply echoes, empty when the line had none
    long long n = 0;          // Step: ticks, never 0. SeekTick: the movie tick. Watch, Record: 1 for on.
    double x = 0.0;           // Rate
    std::string text;         // a path, a place, a label, or why the line is Bad
};

// Most ticks one `step` moves, in either direction.
constexpr long long kMaxStepTicks = 1000000000;

// One socket line as a command: an optional `@<id>` word, then the verb and its arguments.
// A line that is not a command comes back as Bad with the reason in `text`.
Command parse_command(const std::string &line);

} // namespace tas
