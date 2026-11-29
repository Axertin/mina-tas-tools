#include "session.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "MinaModAPI.h"
#include "MinaModEnums.h"
#include "MinaModHooks.h"
#include "config.hpp"
#include "log.hpp"
#include "movie.hpp"
#include "probes.hpp"
#include "record.hpp"
#include "takeover.hpp"
#include "telemetry.hpp"
#include "text.hpp"
#include "transport.hpp"
#include "vclock.hpp"
#include "verify.hpp"

namespace tas::session
{
namespace
{

using ull = unsigned long long;
using interp::kNoRoom;

MinaModAPI *g_mm = nullptr;
std::string g_mod_path;

std::uint32_t g_last_room = kNoRoom;
std::int32_t g_last_gamestate = -1;

// Once faked as present, controller 0 stays present. Dropping it reads as an unplug and
// opens the pause screen.
bool g_took_controller = false;

// What the controller hook last wrote, and the part of the raw state before that write that
// was the controller's own. See record::real_pad.
Pad g_wrote, g_real;

// keysDown of a tick being recorded, as the keyboard hook received it.
std::uint32_t g_keys_down[record::kKeyWords] = {};
// Set by the keyboard hook on such a tick. Tells the mouse hook to put the keys back.
bool g_restore_keys = false;

constexpr int kHotkeys[] = {YC_KEY_F5, YC_KEY_F6, YC_KEY_F7, YC_KEY_F8, YC_KEY_F9, YC_KEY_F10, YC_KEY_F12};

// Every button a movie line can name.
constexpr std::uint64_t kNamedButtons = (1ull << (YC_INPUT_RSTICK_RIGHT + 1)) - 1;

// The file slot a staged save borrows. Save writing is off all session, so the slot only
// changes in memory.
constexpr std::uint32_t kSlot = 9;

// The global random stream's four words of JSF32 state, or null if it could not be proved.
std::uint32_t *g_rand = nullptr;

// Turns save writing off and reads the flag back. False means a movie must not touch a slot.
bool writes_are_off()
{
    if (g_mm->SetSaveWriteEnabled == nullptr)
    {
        transport::refuse("this build's mod API cannot turn save writing off, so a movie would write over a real save slot");
        return false;
    }
    g_mm->SetSaveWriteEnabled(false);
    if (g_mm->IsSaveWriteEnabled != nullptr && g_mm->IsSaveWriteEnabled())
    {
        transport::refuse("save writing is still on after being asked to stop, and borrowing a slot would then reach the disk and Steam Cloud");
        return false;
    }
    return true;
}

// The save `loadsave new` reads, spelled as the parser spells a writesave target.
std::string canonical_save_path()
{
    return (std::filesystem::path(g_mod_path) / "new-game.ycsave").lexically_normal().generic_string();
}

// Seeds the stream and starts the launch of a save.
bool load_save(const std::string &what)
{
    if (!probes::layouts_known())
    {
        transport::refuse(fmt("loadsave drives the profile menu through offsets read from other game revisions, and this is revision %u", probes::revision()));
        return false;
    }
    const std::string path = (what == "new") ? canonical_save_path() : what;
    const std::string text = read_file(path);
    if (text.empty())
    {
        transport::refuse(
            fmt("loadsave cannot read '%s'%s", path.c_str(), (what == "new") ? ". Produce it once with writesave, see the movies directory" : ""));
        return false;
    }
    // A real save is ycData text naming a SaveSlot. Anything else would blank the slot.
    if (text.rfind("[YCD Version: 1]", 0) != 0 || text.find("SaveSlot") == std::string::npos)
    {
        transport::refuse(fmt("'%s' does not look like a .ycsave (expected ycData text with a SaveSlot)", path.c_str()));
        return false;
    }
    if (!writes_are_off())
        return false;
    const std::uint32_t rate = transport::movie().tick_rate;
    if (vclock::tick_rate() != rate)
    {
        if (!probes::set_tick_rate(rate))
        {
            transport::refuse(
                fmt("the game ticks at %u, the movie's TickRate is %u, and the game's rate could not be found to set it", vclock::tick_rate(), rate));
            return false;
        }
        vclock::set_tick_rate(rate);
        plog("loadsave: tick rate set to %u", rate);
    }
    const std::uint32_t seed = transport::movie().seed;
    plog("loadsave %s (%llu bytes for slot %u, seed 0x%08X)", path.c_str(), static_cast<ull>(text.size()), kSlot, seed);
    // The launch seeds the stream before the load: entities spawned during it draw from the
    // stream.
    return takeover::begin(transport::run().launch, text, kSlot, seed);
}

// Captures the live save to a file. Refuses the canonical save's own path.
bool write_save(const std::string &path)
{
    if (same_path(path, canonical_save_path()))
    {
        transport::refuse(fmt("writesave will not overwrite the canonical save at %s. Write to a staging path and copy it into "
                              "packaging/new-game.ycsave once you have looked at it",
                              path.c_str()));
        return false;
    }
    g_mm->PlayerFlushToSave();
    char *blob = g_mm->GetActiveSaveSlotContents();
    // An empty capture written out would later blank a slot.
    if (blob == nullptr || blob[0] == '\0')
    {
        if (blob != nullptr)
            g_mm->Free(blob);
        transport::refuse("writesave got empty save contents back from the game and will not keep them");
        return false;
    }
    const std::size_t len = strlen(blob);
    std::ofstream f(path, std::ios::binary);
    f.write(blob, static_cast<std::streamsize>(len)).flush();
    g_mm->Free(blob);
    if (!f)
    {
        transport::refuse(fmt("writesave cannot write '%s'", path.c_str()));
        return false;
    }
    plog("writesave: %llu bytes to %s (game revision %u)", static_cast<ull>(len), path.c_str(), probes::revision());
    return true;
}

// The game as the interpreter sees it.
struct GameHost final : interp::Host
{
    std::uint32_t room() override
    {
        return (g_mm->GetRoomIndex != nullptr) ? g_mm->GetRoomIndex() : kNoRoom;
    }
    bool room_ready() override
    {
        return probes::room_clock() != nullptr;
    }
    int control() override
    {
        const int c = probes::control();
        if (c < 0)
            transport::refuse("waitcontrol reads the player's in-control timer, which has not proved itself in this session. It proves "
                              "itself once the player has been in control for thirty movie ticks running");
        return c;
    }
    std::int32_t player_state() override
    {
        if (probes::reads_player() && probes::player_control_time() == nullptr)
            return interp::kNoPlayer;
        const probes::Gates g = probes::gates();
        if (!g.proved)
        {
            transport::refuse("waitstate cannot read the player's state, because its fields do not corroborate each other on this build");
            return interp::kNoStateReader;
        }
        return g.state;
    }
    bool position(float &x, float &y) override
    {
        if (g_mm->PlayerGetPos == nullptr || probes::player_control_time() == nullptr)
            return false;
        g_mm->PlayerGetPos(&x, &y);
        return true;
    }
    std::uint64_t world_hash() override
    {
        return verify::fingerprint();
    }
    void waited(const Step &s, std::uint32_t ticks) override
    {
        transport::waited(s, ticks);
    }
    bool run(const Step &s) override
    {
        switch (s.cmd)
        {
        case Cmd::LoadSave:
            return load_save(s.text);
        case Cmd::WriteSave:
            return write_save(s.text);
        case Cmd::GotoState:
        {
            if (g_mm->GetEnumInt == nullptr || g_mm->TransitionToGameState == nullptr)
                return false;
            const std::int32_t target = g_mm->GetEnumInt(s.text.c_str());
            plog("gotostate %s (=%d)", s.text.c_str(), target);
            g_mm->TransitionToGameState(target);
            return true;
        }
        case Cmd::Seed:
            plog("seed 0x%08X", s.arg);
            g_mm->SeedGameRand(s.arg);
            return true;
        default:
            return true;
        }
    }
};
GameHost g_host;

// Logs the movie tick rate every 600 ticks.
void report_rate(std::uint64_t movie_tick)
{
    using clock = std::chrono::steady_clock;
    static clock::time_point mark;
    static std::uint64_t mark_tick = 0;
    // A restart resets the counter, so the sample starts over.
    const bool reset = mark_tick == 0 || movie_tick < mark_tick;
    if (!reset && movie_tick - mark_tick < 600)
        return;
    const double secs = std::chrono::duration<double>(clock::now() - mark).count();
    if (!reset && secs > 0.0)
    {
        const double rate = static_cast<double>(movie_tick - mark_tick) / secs;
        plog("movie tick %llu: %.1f ticks/sec, %.0f%% of realtime", static_cast<ull>(movie_tick), rate, 100.0 * rate / vclock::tick_rate());
    }
    mark = clock::now();
    mark_tick = movie_tick;
}

// Records an arrival. If it differs from the same arrival of the previous pass, logs DESYNC
// and pauses the run.
void note_arrival(Run &run, std::uint32_t room, float x, float y)
{
    // Rooms the engine passes through while booting have no player.
    if (probes::player_control_time() == nullptr)
        return;
    Arrival a;
    a.room = room;
    a.movie_tick = run.cursor.movie_tick;
    a.pc = run.cursor.pc;
    a.x = x;
    a.y = y;
    a.rand_ok = (g_rand != nullptr);
    if (a.rand_ok)
        memcpy(a.rand, g_rand, sizeof(a.rand));

    const std::size_t i = run.arrivals.size();
    run.arrivals.push_back(a);
    plog("arrival %llu: room %u on movie tick %llu, rand %08X %08X %08X %08X", static_cast<ull>(i), room, static_cast<ull>(a.movie_tick), a.rand[0], a.rand[1],
         a.rand[2], a.rand[3]);
    const std::vector<Arrival> &prev = transport::previous_arrivals();
    if (i >= prev.size())
        return;
    const Arrival &was = prev[i];
    const bool same_rand = !a.rand_ok || !was.rand_ok || memcmp(a.rand, was.rand, sizeof(a.rand)) == 0;
    if (was.room == room && was.movie_tick == a.movie_tick && was.x == a.x && was.y == a.y && same_rand)
        return;
    plog("DESYNC at arrival %llu: this pass reached room %u on movie tick %llu at (%.4f, %.4f) rand %08X %08X %08X %08X, the last one reached room %u on "
         "movie tick %llu at (%.4f, %.4f) rand %08X %08X %08X %08X",
         static_cast<ull>(i), room, static_cast<ull>(a.movie_tick), static_cast<double>(a.x), static_cast<double>(a.y), a.rand[0], a.rand[1], a.rand[2],
         a.rand[3], was.room, static_cast<ull>(was.movie_tick), static_cast<double>(was.x), static_cast<double>(was.y), was.rand[0], was.rand[1], was.rand[2],
         was.rand[3]);
    run.stop_pending = true;
    run.stop_holds = false;
    run.stop_reason = "desync";
}

void log_gamestate_change(std::uint64_t tick)
{
    if (g_mm->GetCurrentGameState == nullptr)
        return;
    const std::int32_t gs = g_mm->GetCurrentGameState();
    if (gs == g_last_gamestate)
        return;
    plog("gamestate %d -> %d at tick %llu", g_last_gamestate, gs, static_cast<ull>(tick));
    g_last_gamestate = gs;
}

// Logs a change of room, and on a movie tick records it as an arrival.
void note_room_change(Run &run, std::uint64_t tick, bool counted)
{
    const std::uint32_t room = g_host.room();
    if (room == g_last_room)
        return;
    float px = 0.0f, py = 0.0f;
    if (g_mm->PlayerGetPos != nullptr)
        g_mm->PlayerGetPos(&px, &py);
    plog("room %u -> %u at tick %llu, movie tick %llu, pos (%.4f, %.4f)", g_last_room, room, static_cast<ull>(tick), static_cast<ull>(run.cursor.movie_tick),
         static_cast<double>(px), static_cast<double>(py));
    g_last_room = room;
    // kNoRoom and the rooms a launch passes through are not arrivals.
    if (room != kNoRoom && counted)
    {
        note_arrival(run, room, px, py);
        run.room_start_tick = run.cursor.movie_tick;
    }
}

// The rate is set when a save launches and nothing holds it after that, so the options menu
// can move it. That stops the movie.
void check_tick_length(Run &run, float dt)
{
    const std::uint32_t rate = transport::movie().tick_rate;
    const float want = 1.0f / static_cast<float>(rate);
    if (!(dt - want > 0.0001f || want - dt > 0.0001f))
        return;
    plog("tick dt is %.6f but the movie's TickRate is %u, stopping", static_cast<double>(dt), rate);
    run.stop_pending = true;
    run.stop_holds = true;
    run.stop_reason = fmt("refusal: the game is not ticking at the movie's TickRate of %u, which a loadsave sets", rate);
}

// One tick as a JSON record for the clients that asked to watch.
void send_record()
{
    const transport::Status &st = transport::status();
    const Run &run = transport::run();
    const probes::Gates g = probes::gates();
    const std::uint32_t room = g_host.room();
    const float *rc = probes::room_clock();
    float x = 0.0f, y = 0.0f;
    if (g_mm->PlayerGetPos != nullptr)
        g_mm->PlayerGetPos(&x, &y);
    std::uint32_t rand[4] = {};
    if (g_rand != nullptr)
        memcpy(rand, g_rand, sizeof(rand));
    char btn[128];
    button_names(run.pad.buttons, btn, sizeof(btn));
    telemetry::send(telemetry::kWatchers,
                    fmt("{\"event\":\"tick\",\"tick\":%llu,\"movie_tick\":%llu,\"file\":%s,\"line\":%u,\"pc\":%llu,\"steps\":%llu,\"remaining\":%u,"
                        "\"state\":\"%s\",\"dropped\":%u,\"room\":%d,\"room_clock\":%.6f,\"x\":%.4f,\"y\":%.4f,"
                        "\"buttons\":%llu,\"btn\":\"%s\",\"lx\":%d,\"ly\":%d,\"rx\":%d,\"ry\":%d,"
                        "\"rand\":[%u,%u,%u,%u],"
                        "\"player\":{\"proved\":%s,\"state\":%d,\"state_name\":\"%s\",\"next\":%d,\"ticks_in_state\":%d,"
                        "\"weapon\":%d,\"charge\":%.6f,\"charge_live\":%.6f,\"threshold\":%.6f,\"max\":%.6f,\"grace\":%d,"
                        "\"charged\":%s,\"latch\":%s,\"can_charge\":%s,\"can_continue\":%s,"
                        "\"control\":%.4f,\"control_known\":%s}}",
                        static_cast<ull>(transport::engine_tick()), static_cast<ull>(run.cursor.movie_tick), jstr(st.file).c_str(), st.line,
                        static_cast<ull>(run.cursor.pc), static_cast<ull>(st.steps), st.remaining, st.state.c_str(), telemetry::dropped(),
                        (room == kNoRoom) ? -1 : static_cast<int>(room), (rc != nullptr) ? static_cast<double>(*rc) : -1.0, static_cast<double>(x),
                        static_cast<double>(y), static_cast<ull>(run.pad.buttons), btn, static_cast<int>(run.pad.lx), static_cast<int>(run.pad.ly),
                        static_cast<int>(run.pad.rx), static_cast<int>(run.pad.ry), rand[0], rand[1], rand[2], rand[3], g.proved ? "true" : "false", g.state,
                        state_name(g.state), g.next_state, g.ticks_in_state, g.weapon, static_cast<double>(g.charge), static_cast<double>(g.charge_live),
                        static_cast<double>(g.threshold), static_cast<double>(g.max_charge), g.grace, g.charged ? "true" : "false", g.latch ? "true" : "false",
                        g.can_charge ? "true" : "false", g.can_continue ? "true" : "false", static_cast<double>(g.control_time),
                        g.control_known ? "true" : "false"));
}

} // namespace

void init(MinaModAPI *mm, const std::string &mod_path)
{
    g_mm = mm;
    g_mod_path = mod_path;
    plog_init(mm);
    config::load(mod_path);
    probes::init(mm);
    g_rand = probes::find_rand_state();
    if (g_rand != nullptr)
        logf(Level::Info, "random stream state located and proved at %p", static_cast<void *>(g_rand));
    else
        logf(Level::Warn, "could not locate the random stream state, so room arrivals are compared without it");
    telemetry::init();
    transport::init(mm, g_host);
}

void on_fixed_update(void *pctx, void *caller)
{
    Run &run = transport::run();
    const std::uint64_t tick = ++transport::engine_tick();
    const float dt = (pctx != nullptr) ? static_cast<const FixedUpdateCtx *>(pctx)->elapsed : 0.0f;
    probes::on_fixed_update(caller, dt);
    vclock::on_fixed_update(caller, dt);
    const TickKind kind = run.next_tick;
    run.next_tick = TickKind::Free;
    const bool counted = kind == TickKind::Movie || kind == TickKind::Record;

    log_gamestate_change(tick);
    note_room_change(run, tick, counted);
    takeover::on_fixed_update(run.launch);

    if (counted)
    {
        report_rate(run.cursor.movie_tick);
        if (pctx != nullptr)
        {
            check_tick_length(run, dt);
            probes::prove_control_timer(dt);
        }
    }

    if (telemetry::watched() && transport::mode() != transport::Mode::Seeking)
        send_record();
}

void on_controller_update(void *pctx)
{
    if (pctx == nullptr)
        return;
    auto *ctx = static_cast<ycControllerUpdateCtx *>(pctx);
    Run &run = transport::run();
    if (run.next_tick == TickKind::Free && !g_took_controller)
        return; // never injected, so a real pad is left alone

    // Written, not merged, so a real pad cannot reach a movie. The pad is neutral on every tick
    // that is neither an input step's nor recorded.
    Pad d;
    if (run.next_tick == TickKind::Movie)
        d = run.pad;
    const Pad before = g_real;
    g_real = Pad{};
    if (run.next_tick == TickKind::Record)
    {
        // Controller (if present) plus keys, written the same way as a movie's pad. The game sets
        // `exists` afresh before each call.
        if (ctx->exists != nullptr && *ctx->exists && ctx->buttonDown != nullptr && ctx->leftStickX != nullptr && ctx->leftStickY != nullptr &&
            ctx->rightStickX != nullptr && ctx->rightStickY != nullptr)
            g_real = record::real_pad(Pad{*ctx->buttonDown, *ctx->leftStickX, *ctx->leftStickY, *ctx->rightStickX, *ctx->rightStickY}, g_wrote, before);
        d.buttons = (g_real.buttons | record::buttons(g_keys_down)) & kNamedButtons;
        d.lx = record::quantise(g_real.lx);
        d.ly = record::quantise(g_real.ly);
        d.rx = record::quantise(g_real.rx);
        d.ry = record::quantise(g_real.ry);
        run.pad = d;
        run.recorded = true;
    }
    g_wrote = d;

    if (ctx->buttonDown != nullptr)
        *ctx->buttonDown = d.buttons;
    if (ctx->leftStickX != nullptr)
        *ctx->leftStickX = d.lx;
    if (ctx->leftStickY != nullptr)
        *ctx->leftStickY = d.ly;
    if (ctx->rightStickX != nullptr)
        *ctx->rightStickX = d.rx;
    if (ctx->rightStickY != nullptr)
        *ctx->rightStickY = d.ry;
    if (ctx->exists != nullptr)
        *ctx->exists = true;
    g_took_controller = true;
}

void on_keyboard_update(void *pctx)
{
    if (pctx == nullptr || transport::mode() == transport::Mode::NoMovie)
        return;
    auto *ctx = static_cast<ycKeyboardUpdateCtx *>(pctx);
    // The keyboard is zeroed while a movie is loaded, so typing cannot reach the run. The game
    // writes this mask back into its raw key array after the hook. Hotkeys are read from that
    // array, so their bits are kept.
    std::uint32_t keep[record::kKeyWords] = {};
    for (const int key : kHotkeys)
        keep[key / 32] |= 1u << (key % 32);
    memset(g_keys_down, 0, sizeof(g_keys_down));
    if (ctx->keysDown != nullptr)
        for (int i = 0; i < record::kKeyWords; ++i)
        {
            // A recorded tick takes its keys from here, minus the hotkeys.
            if (transport::run().next_tick == TickKind::Record)
                g_keys_down[i] = ctx->keysDown[i] & ~keep[i];
            ctx->keysDown[i] &= keep[i];
        }
    g_restore_keys = transport::run().next_tick == TickKind::Record;
    if (ctx->keysDownFirstFrame != nullptr)
        memset(ctx->keysDownFirstFrame, 0, record::kKeyWords * sizeof(std::uint32_t));
}

void on_mouse_update()
{
    // The game has just stored the zeroed mask over its key array. There a key still held reads
    // as up, and its release changes nothing. While recording, the keys the keyboard hook saw
    // are put back. A release that lands between the game's store and this one is overwritten,
    // and the key reads as held until it is pressed and released again.
    auto *keys = const_cast<float *>(probes::keys());
    if (!g_restore_keys || keys == nullptr)
        return;
    g_restore_keys = false;
    for (int k = 0; k < record::kKeyCount; ++k)
        if ((g_keys_down[k / 32] >> (k % 32) & 1u) != 0)
            keys[k] = 1.0f;
}

void on_world_update_end(void *ctx)
{
    takeover::on_world_update_end(transport::run().launch, ctx);
}

} // namespace tas::session
