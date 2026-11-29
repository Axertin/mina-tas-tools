// The socket's command parser and the JSON text helpers, with no game.

#include <cassert>
#include <cstdio>
#include <string>

#include "command.hpp"
#include "text.hpp"

namespace
{

using tas::Command;
using tas::parse_command;

void verbs_and_ids()
{
    assert(parse_command("play").kind == Command::Play);
    assert(parse_command("pause").kind == Command::Pause);
    assert(parse_command("restart").kind == Command::Restart);
    assert(parse_command("status").kind == Command::GetStatus);
    assert(parse_command("labels").kind == Command::Labels);
    assert(parse_command("hashdump /tmp/a b.txt").kind == Command::HashDump && parse_command("hashdump /tmp/a b.txt").text == "/tmp/a b.txt");
    assert(parse_command("hashdump").kind == Command::Bad);
    const Command c = parse_command("@q7 status");
    assert(c.kind == Command::GetStatus && c.id == "q7" && c.verb == "status");
    assert(parse_command("status").id.empty());
    assert(parse_command("").kind == Command::Bad && parse_command("@9").kind == Command::Bad && parse_command("@9").id == "9");
    assert(parse_command("fly").kind == Command::Bad && parse_command("fly").verb == "fly");
}

void leading_and_repeated_spaces()
{
    assert(parse_command("  play").kind == Command::Play);
    assert(parse_command("   ").kind == Command::Bad);
    assert(parse_command("@1   step   3").n == 3);
    // The verb's letters turning up earlier in the line do not move where the argument starts.
    const Command c = parse_command("@load load /tmp/a b.tas");
    assert(c.kind == Command::Load && c.id == "load" && c.text == "/tmp/a b.tas");
    assert(parse_command("  load   /x/y z.tas").text == "/x/y z.tas");
    assert(parse_command("load").kind == Command::Bad && parse_command("load ").kind == Command::Bad);
}

void step_counts_are_bounded()
{
    assert(parse_command("step").n == 1);
    assert(parse_command("step 5").n == 5 && parse_command("step -5").n == -5);
    assert(parse_command("step 1000000000").kind == Command::Step);
    for (const char *line : {"step 0", "step 1000000001", "step 4294967296", "step -9223372036854775808", "step 99999999999999999999", "step 3x", "step x"})
        assert(parse_command(line).kind == Command::Bad);
}

void seeks()
{
    assert(parse_command("seek tick 900").kind == Command::SeekTick && parse_command("seek tick 900").n == 900);
    assert(parse_command("seek tick 0").kind == Command::SeekTick);
    for (const char *line : {"seek tick -1", "seek tick", "seek tick 99999999999999999999", "seek tick 9x", "seek"})
        assert(parse_command(line).kind == Command::Bad);
    assert(parse_command("seek end").kind == Command::SeekEnd);
    const Command label = parse_command("seek label boss");
    assert(label.kind == Command::SeekLabel && label.text == "boss");
    for (const char *line : {"seek #boss", "seek label", "seek label two words"})
        assert(parse_command(line).kind == Command::Bad);
    const Command place = parse_command("seek C:/my movies/a.tas:12");
    assert(place.kind == Command::SeekLine && place.text == "C:/my movies/a.tas:12");
}

void the_rest()
{
    assert(parse_command("break a.tas:3").kind == Command::BreakAt && parse_command("break a.tas:3").text == "a.tas:3");
    assert(parse_command("unbreak 4").kind == Command::Unbreak && parse_command("unbreak all").kind == Command::UnbreakAll);
    assert(parse_command("break").kind == Command::Bad && parse_command("unbreak").kind == Command::Bad);
    assert(parse_command("rate 0.5").kind == Command::Rate && parse_command("rate 0.5").x == 0.5);
    for (const char *line : {"rate", "rate fast", "rate 0", "rate 9", "rate nan"})
        assert(parse_command(line).kind == Command::Bad);
    assert(parse_command("watch on").n == 1 && parse_command("watch off").n == 0 && parse_command("watch").kind == Command::Bad);
    assert(parse_command("record").kind == Command::Record && parse_command("record").n == 1 && parse_command("record on").n == 1);
    assert(parse_command("record off").kind == Command::Record && parse_command("record off").n == 0 && parse_command("record now").kind == Command::Bad);
}

void fmt_is_as_long_as_it_needs_to_be()
{
    const std::string big(5000, 'x');
    const std::string out = tas::fmt("{\"a\":%s,\"n\":%d}", tas::jstr(big).c_str(), 7);
    assert(out.size() == 5014 && out.back() == '}' && out.rfind(",\"n\":7}") == out.size() - 7);
    assert(tas::fmt("%s", "").empty());
}

void jstr_escapes_what_json_cannot_carry()
{
    using tas::jstr;
    assert(jstr("a\"b\\c") == "\"a\\\"b\\\\c\"");
    assert(jstr("tab\there\n") == "\"tab\\u0009here\\u000a\"");
    // Well-formed UTF-8 passes through.
    assert(jstr("caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80") == "\"caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80\"");
    // A lone Latin-1 byte, a cut-off sequence, an overlong form and a surrogate do not.
    assert(jstr("caf\xE9") == "\"caf\\ufffd\"");
    assert(jstr("\xE2\x82") == "\"\\ufffd\\ufffd\"");
    assert(jstr("\xC0\xAF") == "\"\\ufffd\\ufffd\"");
    assert(jstr("\xED\xA0\x80") == "\"\\ufffd\\ufffd\\ufffd\"");
    assert(jstr("\xFF!") == "\"\\ufffd!\"");
}

} // namespace

void a_relative_path_goes_under_the_directory()
{
    assert(tas::under("/mods/mina-tas", "example.tas") == "/mods/mina-tas/example.tas");
    assert(tas::under("/mods/mina-tas", "runs/a.tas") == "/mods/mina-tas/runs/a.tas");
    assert(tas::under("/mods/mina-tas", "/home/me/a.tas") == "/home/me/a.tas");
    assert(tas::under("", "a.tas") == "a.tas");
#ifdef _WIN32
    assert(tas::under("C:/mods/mina-tas", "Z:/home/me/a.tas") == "Z:/home/me/a.tas");
#endif
}

int main()
{
    verbs_and_ids();
    leading_and_repeated_spaces();
    step_counts_are_bounded();
    seeks();
    the_rest();
    fmt_is_as_long_as_it_needs_to_be();
    jstr_escapes_what_json_cannot_carry();
    a_relative_path_goes_under_the_directory();
    std::puts("test_command: all checks passed");
    return 0;
}
