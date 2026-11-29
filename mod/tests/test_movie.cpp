// Checks the parser on the host, with no game and no display.

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#include "MinaModEnums.h"
#include "movie.hpp"

namespace
{

void headers_and_comments()
{
    const tas::Movie m = tas::parse("# a comment\n"
                                    "Seed: 0x5EED1234\n"
                                    "TickRate: 120\n");
    assert(m.ok());
    assert(m.seed == 0x5EED1234u);
    assert(m.tick_rate == 120);
    assert(m.steps.empty());
    assert(tas::parse("10\n").tick_rate == 60);
    assert(tas::parse("TickRate: 60\n").ok());
    assert(!tas::parse("TickRate: 90\n").ok());
    assert(!tas::parse("TickRate: fast\n").ok());
}

void input_lines()
{
    const tas::Movie m = tas::parse("120,R\n"
                                    " 60 , L , BPAD_DOWN \n"
                                    "5,u,d\n");
    assert(m.ok());
    assert(m.steps.size() == 3);

    assert(m.steps[0].frames == 120);
    assert(m.steps[0].buttons == (1ull << YC_INPUT_DPAD_RIGHT));

    // Spaces around a token are ignored. A full button name works beside the short ones.
    assert(m.steps[1].frames == 60);
    assert(m.steps[1].buttons == ((1ull << YC_INPUT_DPAD_LEFT) | (1ull << YC_INPUT_BPAD_DOWN)));

    // Case is ignored.
    assert(m.steps[2].buttons == ((1ull << YC_INPUT_DPAD_UP) | (1ull << YC_INPUT_DPAD_DOWN)));

    assert(m.total_ticks() == 185);
}

void sticks()
{
    const tas::Movie m = tas::parse("10,S:-32768:32767\n"
                                    "10,S2:100:-100,R\n");
    assert(m.ok());
    assert(m.steps[0].lx == -32768 && m.steps[0].ly == 32767);
    assert(m.steps[0].rx == 0 && m.steps[0].ry == 0);
    assert(m.steps[1].rx == 100 && m.steps[1].ry == -100);
    assert(m.steps[1].buttons == (1ull << YC_INPUT_DPAD_RIGHT));
}

void commands()
{
    const tas::Movie m = tas::parse("loadsave new\n"
                                    "gotostate GAMESTATE_CRYPTA\n"
                                    "wait 240\n"
                                    "***\n"
                                    "60,R\n"
                                    "seed 0x1234\n"
                                    "stop\n");
    assert(m.ok());
    assert(m.steps.size() == 7);
    assert(m.steps[0].cmd == tas::Cmd::LoadSave && m.steps[0].text == "new");
    assert(m.steps[1].cmd == tas::Cmd::GotoState && m.steps[1].text == "GAMESTATE_CRYPTA");
    assert(m.steps[2].cmd == tas::Cmd::Wait && m.steps[2].frames == 240);
    assert(m.steps[3].cmd == tas::Cmd::Breakpoint && m.steps[3].line == 4);
    assert(m.steps[4].cmd == tas::Cmd::Input);
    assert(m.steps[5].cmd == tas::Cmd::Seed && m.steps[5].arg == 0x1234);
    assert(m.steps[6].cmd == tas::Cmd::Stop);

    // A word that is not a command is an error.
    for (const char *gone : {"restore\n", "hashon\n", "hashcmp\n", "turbo off\n", "Turbo: 4\n", "break\n", "keyframe\n"})
        assert(!tas::parse(gone).ok());

    // Of the commands only wait takes ticks.
    assert(m.total_ticks() == 300);
}

void errors_are_collected_not_fatal()
{
    // Each mistake gets a message of its own.
    const tas::Movie m = tas::parse("120,NOPE\n"
                                    "notacommand\n"
                                    "10,S:99999:0\n");
    assert(!m.ok());
    assert(m.errors.size() == 3);
    assert(m.errors[0].find("<movie>:1:") == 0);
    assert(m.errors[1].find("<movie>:2:") == 0);
    assert(m.errors[2].find("<movie>:3:") == 0);

    // The bad button is left out of the step.
    assert(m.steps[0].buttons == 0);
}

void zero_length_is_an_error()
{
    const tas::Movie m = tas::parse("0,R\n");
    assert(!m.ok());
}

void comments_strip_trailing_content()
{
    const tas::Movie m = tas::parse("120,R # hold right down the corridor\n");
    assert(m.ok());
    assert(m.steps.size() == 1);
    assert(m.steps[0].frames == 120);
    assert(m.steps[0].buttons == (1ull << YC_INPUT_DPAD_RIGHT));
}

void loadsave_takes_new_or_a_path()
{
    // A path is resolved against the movie that names it. "new" is a keyword and stays as it is.
    const tas::Movie m = tas::parse("loadsave new\nloadsave saves/start.ycsave\n", "movies/run.tas");
    assert(m.ok());
    assert(m.steps[0].text == "new");
    assert(m.steps[1].text == "movies/saves/start.ycsave");

    const tas::Movie bad = tas::parse("loadsave\n");
    assert(!bad.ok());
}

void face_button_aliases_match_what_the_overlay_prints()
{
    // The letters the overlay prints.
    const tas::Movie m = tas::parse("1,A\n1,B\n1,X\n1,Y\n");
    assert(m.ok());
    assert(m.steps[0].buttons == (1ull << YC_INPUT_BPAD_DOWN));
    assert(m.steps[1].buttons == (1ull << YC_INPUT_BPAD_RIGHT));
    assert(m.steps[2].buttons == (1ull << YC_INPUT_BPAD_LEFT));
    assert(m.steps[3].buttons == (1ull << YC_INPUT_BPAD_UP));
}

void revision_header_and_writesave()
{
    const tas::Movie m = tas::parse("Revision: 149150\nwritesave saves/new-game.ycsave\n", "movies/mk.tas");
    assert(m.ok());
    assert(m.revision == 149150);
    assert(m.steps[0].cmd == tas::Cmd::WriteSave);
    assert(m.steps[0].text == "movies/saves/new-game.ycsave");

    const tas::Movie bad = tas::parse("writesave\n");
    assert(!bad.ok());
}

void unknown_header_is_reported()
{
    const tas::Movie m = tas::parse("Wat: 3\n");
    assert(!m.ok());
}

void a_colon_inside_an_argument_is_not_a_header()
{
    const tas::Movie m = tas::parse("loadsave C:/saves/a.ycsave\nwritesave C:\\out\\b.ycsave\nwait 1\n");
    assert(m.ok() && m.steps.size() == 3);
    assert(m.steps[0].cmd == tas::Cmd::LoadSave && m.steps[1].cmd == tas::Cmd::WriteSave);
    // One word and a colon is still a header, known or not.
    assert(tas::parse("Seed : 7\n").seed == 7 && !tas::parse("loadsave: x\n").ok());
}

// A directory under the system temp path for tests that read files. Removed with the object.
struct TmpDir
{
    std::filesystem::path dir;
    TmpDir() : dir(std::filesystem::temp_directory_path() / ("test_movie_" + std::to_string(std::random_device{}())))
    {
        std::filesystem::create_directories(dir);
    }
    ~TmpDir()
    {
        std::filesystem::remove_all(dir);
    }
    void put(const char *rel, const char *text) const
    {
        const std::filesystem::path p = dir / rel;
        std::filesystem::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << text;
    }
    std::string path(const char *rel) const
    {
        return (dir / rel).lexically_normal().generic_string();
    }
};

void read_splices_and_nests()
{
    TmpDir t;
    t.put("seg/inner.tas", "30,R\n");
    t.put("seg/outer.tas", "read inner.tas\n60,L\nread inner.tas\n");

    const tas::Movie m = tas::parse("Seed: 7\nread seg/outer.tas\n120,U\n", t.path("root.tas"));
    assert(m.ok());
    assert(m.seed == 7);

    // Spliced in timeline order: inner, outer's own line, inner again, then the root's line.
    assert(m.steps.size() == 4);
    assert(m.steps[0].frames == 30);
    assert(m.steps[1].frames == 60);
    assert(m.steps[2].frames == 30);
    assert(m.steps[3].frames == 120);
    assert(m.total_ticks() == 240);

    // A path is resolved against the file that reads it.
    assert(m.file_of(m.steps[0]) == t.path("seg/inner.tas"));
    assert(m.file_of(m.steps[3]) == t.path("root.tas"));
}

void errors_name_the_file_they_came_from()
{
    TmpDir t;
    t.put("seg/bad.tas", "10,NOPE\n");
    const tas::Movie m = tas::parse("read seg/bad.tas\n", t.path("root.tas"));
    assert(!m.ok());
    assert(m.errors[0].find(t.path("seg/bad.tas") + ":1:") == 0);
}

void header_in_an_included_file_is_an_error()
{
    // Headers apply to the whole run, so a file that is read cannot carry one.
    TmpDir t;
    t.put("seg/s.tas", "Seed: 99\n10,R\n");
    const tas::Movie m = tas::parse("Seed: 7\nread seg/s.tas\n", t.path("root.tas"));
    assert(!m.ok());
    assert(m.seed == 7);
}

void a_cycle_is_caught()
{
    TmpDir t;
    t.put("a.tas", "read b.tas\n");
    t.put("b.tas", "read a.tas\n");
    const tas::Movie m = tas::parse("read a.tas\n", t.path("root.tas"));
    assert(!m.ok());
    bool said_cycle = false;
    for (const std::string &e : m.errors)
        if (e.find("cycle") != std::string::npos)
            said_cycle = true;
    assert(said_cycle);
}

// The root is caught reading itself even when a read spells it differently.
void a_root_reading_itself_is_caught_on_the_spot()
{
    TmpDir t;
    t.put("x.tas", "read x.tas\n10,R\n");
    const tas::Movie m = tas::parse_file((t.dir / "." / "x.tas").string());
    assert(!m.ok());
    assert(m.steps.size() == 1);
    assert(m.files.size() == 1);
}

void a_swapped_file_is_read_as_the_text_given()
{
    TmpDir t;
    t.put("seg/inner.tas", "30,R\nstop\n");
    t.put("seg/outer.tas", "read inner.tas\n");
    t.put("root.tas", "read seg/outer.tas\n");
    const tas::Movie m = tas::parse_file(t.path("root.tas"), t.path("seg/inner.tas"), "30,R\n5,L\nstop\n");
    assert(m.ok());
    assert(m.steps.size() == 3);
    assert(m.steps[1].frames == 5 && m.steps[1].line == 2);
    assert(m.file_of(m.steps[1]) == t.path("seg/inner.tas"));
    assert(tas::read_file(t.path("seg/inner.tas")) == "30,R\nstop\n");

    const tas::Movie root = tas::parse_file(t.path("root.tas"), t.path("root.tas"), "10,U\n");
    assert(root.ok() && root.steps.size() == 1 && root.steps[0].frames == 10);
}

void a_file_that_cannot_be_opened_is_an_error()
{
    TmpDir t;
    assert(!tas::parse("read nope.tas\n", t.path("root.tas")).ok());

    const tas::Movie m = tas::parse_file(t.path("nope.tas"));
    assert(m.errors.size() == 1 && m.errors[0].find(t.path("nope.tas") + ": cannot open") == 0);
    assert(tas::file_stamp(t.path("nope.tas")) == 0);
    t.put("here.tas", "1,R\n");
    assert(tas::file_stamp(t.path("here.tas")) != 0);
}

// A reload compares steps, so a comment or blank line added before a step does not change
// it.
void same_step_ignores_line_numbers_but_not_content()
{
    const tas::Movie a = tas::parse("Seed: 1\n\n  30,R\n  wait 60\n  stop\n");
    const tas::Movie b = tas::parse("Seed: 1\n\n# a note added while editing\n\n  30,R\n  wait 60\n  stop\n  60,L\n");
    assert(a.ok() && b.ok());
    assert(a.steps.size() == 3 && b.steps.size() == 4);
    for (std::size_t i = 0; i < a.steps.size(); ++i)
        assert(tas::same_step(a.steps[i], b.steps[i]));
    assert(a.steps[0].line != b.steps[0].line);

    const tas::Movie c = tas::parse("Seed: 1\n\n  31,R\n  wait 60\n  stop\n");
    assert(c.ok() && !tas::same_step(a.steps[0], c.steps[0])); // one tick more

    const tas::Movie d = tas::parse("Seed: 1\n\n  30,L\n  wait 60\n  stop\n");
    assert(d.ok() && !tas::same_step(a.steps[0], d.steps[0])); // another button
}

void waitroom_parses_as_a_bare_command()
{
    const tas::Movie m = tas::parse("Seed: 1\n\n  waitroom\n  30,R\n  waitroom\n  stop\n");
    assert(m.ok());
    assert(m.steps.size() == 4);
    assert(m.steps[0].cmd == tas::Cmd::WaitRoom);
    assert(m.steps[1].cmd == tas::Cmd::Input);
    assert(m.steps[2].cmd == tas::Cmd::WaitRoom);
    assert(m.steps[0].frames == 0);
    assert(tas::same_step(m.steps[0], m.steps[2]));
}

void asserts_take_a_room_a_position_or_a_hash()
{
    const tas::Movie m = tas::parse("assert room 3\nassert pos 189.2 -255.595\nassert pos 1 2 0.5\nassert hash CF52A9425EC91405\n");
    assert(m.ok() && m.steps.size() == 4);
    assert(m.steps[0].cmd == tas::Cmd::AssertRoom && m.steps[0].arg == 3);
    assert(m.steps[1].cmd == tas::Cmd::AssertPos && m.steps[1].x > 189.1f && m.steps[1].y < -255.5f && m.steps[1].tolerance == 0.001f);
    assert(m.steps[2].tolerance == 0.5f);
    assert(m.steps[3].cmd == tas::Cmd::AssertHash && m.steps[3].hash == 0xCF52A9425EC91405ull);
    assert(m.total_ticks() == 0);
    assert(tas::step_text(m.steps[3]) == "assert hash CF52A9425EC91405");
    assert(!tas::same_step(m.steps[1], m.steps[2]));

    for (const char *bad : {"assert\n", "assert room\n", "assert room x\n", "assert pos 1\n", "assert pos 1 2 -1\n", "assert hash CF52\n",
                            "assert hash 0xCF52A9425EC914\n", "assert tick 5\n"})
        assert(tas::parse(bad).errors.size() == 1);
}

void waitstate_takes_a_name_or_a_number()
{
    const tas::Movie m = tas::parse("waitstate charging\nwaitstate Charged  Swing\nwaitstate 258\n");
    assert(m.ok() && m.steps.size() == 3);
    assert(m.steps[0].cmd == tas::Cmd::WaitState && m.steps[0].arg == 252);
    assert(m.steps[1].arg == 256 && m.steps[2].arg == 258);
    assert(tas::step_text(m.steps[1]) == "waitstate Charged Swing");
    assert(std::string(tas::state_name(254)) == "smack" && tas::state_name(7)[0] == '\0');

    // Two states are called swing, so the name alone is refused.
    for (const char *bad : {"waitstate\n", "waitstate swing\n", "waitstate nosuch\n"})
        assert(tas::parse(bad).errors.size() == 1);
}

bool says(const tas::Movie &m, const char *what)
{
    return m.errors.size() == 1 && m.errors[0].find(what) != std::string::npos;
}

void a_name_and_a_colon_is_a_label()
{
    const tas::Movie m = tas::parse("first:\nSeed: 7\n# a comment\nstart:\n10,R\n  mid-2:  # extra words\n10,L\n_end:\n");
    assert(m.ok() && m.seed == 7);
    assert(m.steps.size() == 2 && m.labels.size() == 4);
    assert(m.label("first") == 0 && m.label("start") == 0 && m.label("mid-2") == 1);
    // A label after the last step names the end of the movie.
    assert(m.label("_end") == 2);
    assert(m.label("nope") == tas::kNoStep && m.label("START") == tas::kNoStep);
    assert(m.labels[2].line == 6);

    assert(says(tas::parse("twice:\n1,R\ntwice:\n"), "already defined"));

    // A hash is a comment wherever it is.
    const tas::Movie c = tas::parse("#start\n#start\n10,R #note\n");
    assert(c.ok() && c.labels.empty() && c.steps.size() == 1);
}

void a_label_in_a_read_file()
{
    TmpDir t;
    t.put("seg/s.tas", "inner:\n10,R\n");
    const tas::Movie m = tas::parse("5,L\nread seg/s.tas\n", t.path("root.tas"));
    assert(m.ok() && m.label("inner") == 1 && m.labels[0].file == 1);
    assert(says(tas::parse("inner:\nread seg/s.tas\n", t.path("root.tas")), "already defined"));
}

void a_label_is_not_a_header_or_a_command()
{
    // A header's name with no value is a header.
    for (const char *text : {"Seed:\n", "tickrate:\n", "Revision: # none\n"})
        assert(says(tas::parse(text), "wants"));
    assert(says(tas::parse("Speed: 2\n"), "unknown header"));
    // A space before the colon, or a name a label cannot have, leaves a header.
    assert(says(tas::parse("start :\n"), "unknown header"));
    assert(says(tas::parse("a.b:\n"), "unknown header"));

    for (const char *text : {"stop:\n", "Wait:\n", "end:\n", "repeat:\n", "read:\n", "assert:\n"})
        assert(says(tas::parse(text), "cannot be a label"));

    // A button's name is free, since an input line starts with a count.
    const tas::Movie m = tas::parse("start:\n1,START\nA:\nS:\n");
    assert(m.ok() && m.labels.size() == 3 && m.steps.size() == 1);
}

void a_breakpoint_line_keeps_its_own_position()
{
    const tas::Movie m = tas::parse("10,R\n\n  ***\n10,L\n");
    assert(m.ok() && m.steps.size() == 3);
    assert(m.steps[1].cmd == tas::Cmd::Breakpoint && m.steps[1].line == 3);
    assert(m.total_ticks() == 20);
    // Adding one is a change to the steps, so a reload acts on it.
    assert(tas::first_difference(m, tas::parse("10,R\n10,L\n")) == 1);
    // A header that differs is a change from the first step.
    assert(tas::first_difference(tas::parse("Seed: 1\nwait 1\n"), tas::parse("Seed: 2\nwait 1\n")) == 0);
}

void repeat_expands_and_keeps_line_numbers()
{
    const tas::Movie m = tas::parse("1,R\nrepeat 3\n  2,L\n  repeat 2\n    3,U\n  end\nend\n4,D\n");
    assert(m.ok());
    // 1,R then three times (2,L 3,U 3,U) then 4,D
    assert(m.steps.size() == 11);
    assert(m.total_ticks() == 1 + 3 * (2 + 3 + 3) + 4);
    assert(m.steps[1].line == 3 && m.steps[2].line == 5 && m.steps[3].line == 5);
    assert(m.steps[4].line == 3 && m.steps[7].line == 3);
    assert(m.steps[10].line == 8 && m.steps[10].frames == 4);
    assert(m.step_at(0, 8) == 10 && m.step_at(0, 4) == 2 && m.step_at(0, 9) == m.steps.size());

    const tas::Movie open = tas::parse("repeat 2\n1,R\n");
    assert(!open.ok() && open.errors[0].find("<movie>:1:") == 0);
    const tas::Movie stray = tas::parse("1,R\nend\n");
    assert(!stray.ok() && stray.errors[0].find("<movie>:2:") == 0);
    assert(!tas::parse("repeat 0\n1,R\nend\n").ok());
    assert(!tas::parse("repeat\n1,R\nend\n").ok());
    assert(tas::parse("repeat 0\n1,R\nend\n").errors.size() == 1);
    // An error inside a block is reported once, at its own line.
    const tas::Movie bad = tas::parse("repeat 4\n1,NOPE\nend\n");
    assert(bad.errors.size() == 1 && bad.errors[0].find("<movie>:2:") == 0);
    assert(!tas::parse("repeat 100000\nrepeat 100000\n1,R\nend\nend\n").ok());
}

void step_text_reads_back_as_the_same_step()
{
    const tas::Movie m = tas::parse("12,R,A,S:5:-7\nwait 30\nseed 9\n***\nwaitroom\n");
    assert(m.ok());
    for (const tas::Step &s : m.steps)
    {
        const tas::Movie again = tas::parse(tas::step_text(s) + "\n");
        assert(again.ok() && again.steps.size() == 1 && tas::same_step(again.steps[0], s));
    }
}

void files_are_found_by_path_tail()
{
    TmpDir t;
    t.put("seg/inner.tas", "30,R\n");
    const tas::Movie m = tas::parse("read seg/inner.tas\n", t.path("root.tas"));
    assert(m.find_file(t.path("root.tas")) == 0);
    assert(m.find_file("root.tas") == 0);
    assert(m.find_file("seg/inner.tas") == 1 && m.find_file("inner.tas") == 1);
    assert(m.find_file("ner.tas") == -1);
    // Two spellings of one path are one file.
    assert(m.find_file(t.path("seg") + "/./x/../inner.tas") == 1 && m.find_file("seg/../root.tas") == 0);
    assert(m.find_file("SEG/Inner.tas", false) == -1 && m.find_file("SEG/Inner.tas", true) == 1);
    assert(tas::path_key("/A/b/../C.tas", true) == tas::path_key("/a/c.TAS", true) && tas::path_key("/A/c.tas", false) != tas::path_key("/a/c.tas", false));
}

} // namespace

int main()
{
    headers_and_comments();
    input_lines();
    sticks();
    commands();
    errors_are_collected_not_fatal();
    zero_length_is_an_error();
    comments_strip_trailing_content();
    unknown_header_is_reported();
    a_colon_inside_an_argument_is_not_a_header();
    loadsave_takes_new_or_a_path();
    revision_header_and_writesave();
    face_button_aliases_match_what_the_overlay_prints();
    read_splices_and_nests();
    errors_name_the_file_they_came_from();
    header_in_an_included_file_is_an_error();
    a_cycle_is_caught();
    a_root_reading_itself_is_caught_on_the_spot();
    a_file_that_cannot_be_opened_is_an_error();
    a_swapped_file_is_read_as_the_text_given();
    same_step_ignores_line_numbers_but_not_content();
    waitroom_parses_as_a_bare_command();
    asserts_take_a_room_a_position_or_a_hash();
    waitstate_takes_a_name_or_a_number();
    a_name_and_a_colon_is_a_label();
    a_label_in_a_read_file();
    a_label_is_not_a_header_or_a_command();
    a_breakpoint_line_keeps_its_own_position();
    repeat_expands_and_keeps_line_numbers();
    step_text_reads_back_as_the_same_step();
    files_are_found_by_path_tail();
    std::puts("test_movie: all checks passed");
    return 0;
}
