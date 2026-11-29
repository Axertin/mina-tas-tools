#include "vclock.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif

#include "gameaddr.hpp"
#include "log.hpp"
#include "loopfind.hpp"

namespace tas::vclock
{
namespace
{

constexpr std::int64_t kNsPerSec = 1000000000;

// The proved loop, once the clock import and the loop callbacks are replaced.
loopfind::Loop g_loop;
bool g_swapped = false;
// Why the loop is not driven from here. Null while it is or may yet be.
const char *g_refusal = nullptr;
std::uint32_t g_fps = 120; // from the tick length the FixedUpdate hook is handed

// The loop is held while more lists than this wait in the ring, or fewer fences than this are
// free.
constexpr std::uint64_t kMaxQueued = 4;
constexpr std::int64_t kMinFences = 48;
constexpr std::size_t kFenceCount = 6;
bool g_latency_held = false;

using UpdateFn = void (*)(float);
using RenderFn = void (*)();
UpdateFn g_game_update = nullptr;
RenderFn g_game_render = nullptr;

// The first virtual step has to be measured from the loop's top-of-iteration read. After
// Render returns, the next read is at the loop's bottom and the one after is the top of the
// next iteration. That one is kept.
enum : int
{
    kOff,
    kWatching,
    kEngaged
};
std::atomic<int> g_stage{kOff};
std::uint32_t g_watched = 0;
// Iterations the loop may run without reading the clock through the function found for it.
std::uint32_t g_watch_iterations = 0;
constexpr std::uint32_t kWatchLimit = 600;
// Virtual time in the unit of the game's clock import: g_base plus g_ticks ticks at g_rate
// per second. Game thread only.
std::int64_t g_now = 0;
std::int64_t g_base = 0;
std::uint64_t g_ticks = 0;
std::uint32_t g_rate = 0;

FrameFn g_frame = nullptr;
// What this iteration was asked to do, and the next one. The decision is made in Update,
// after the clock read that sized the current iteration, so it applies to the next.
Next g_now_doing;
Next g_next;
bool g_first_iteration = false;

std::uint32_t g_steps = 0; // fixed updates so far this iteration

std::uint64_t g_iterations = 0;
std::uint64_t g_held = 0;
std::uint64_t g_unexpected = 0;
std::uint64_t g_skipped = 0;

// A seek draws once this much real time has passed since the last drawn frame, so a short
// seek shows only where it lands and a long one shows progress.
constexpr std::int64_t kSeekDrawNs = 1000000000;
// Paced playback that is behind schedule skips at most this many draws in a row.
constexpr std::uint32_t kMaxSkips = 12;
// How far behind schedule playback may fall before the schedule is moved up to it.
constexpr std::int64_t kMaxDebtNs = 100000000;
// A held iteration sleeps this long after its draw.
constexpr std::int64_t kHoldNs = 8000000;

std::int64_t g_deadline = 0; // real time the current tick is due
std::uint32_t g_skips = 0;
bool g_was_playing = false;
bool g_draw = true; // whether this iteration's Render runs
std::int64_t g_last_draw_ns = 0;

enum class Read
{
    Real,    // not the loop's read
    Watched, // the loop's read, answered with real time while the first one is being found
    Virtual,
};

// The platforms differ in the import the loop reads, its unit, and how a thread is named,
// slept and yielded.
#if defined(_WIN32)

DWORD g_game_thread = 0; // written on the game thread before g_stage leaves kOff
std::int64_t g_units_per_sec = 0;

bool on_game_thread()
{
    return GetCurrentThreadId() == g_game_thread;
}
void mark_game_thread()
{
    g_game_thread = GetCurrentThreadId();
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    g_units_per_sec = f.QuadPart;
}

std::int64_t real_ns()
{
    LARGE_INTEGER c{}, f{};
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return c.QuadPart / f.QuadPart * kNsPerSec + c.QuadPart % f.QuadPart * kNsPerSec / f.QuadPart;
}

// Wakes up to a millisecond early. Deadlines are absolute, so the schedule absorbs it.
void sleep_until(std::int64_t when)
{
    const std::int64_t ms = (when - real_ns()) / 1000000;
    if (ms > 0)
        Sleep(static_cast<DWORD>(ms));
}
void yield()
{
    Sleep(0);
}

// -max-render-fps makes the loop spin on the clock until an interval has passed. On a clock
// that moves once per iteration that never ends.
bool launched_with_render_cap()
{
    return std::strstr(GetCommandLineA(), "-max-render-fps") != nullptr;
}

Read classify(const void *ret);

BOOL WINAPI hooked_clock(LARGE_INTEGER *out)
{
    const Read read = (out != nullptr) ? classify(TAS_RETURN_ADDRESS()) : Read::Real;
    if (read == Read::Virtual)
    {
        out->QuadPart = g_now;
        return TRUE;
    }
    const BOOL r = QueryPerformanceCounter(out);
    if (read == Read::Watched && ++g_watched == 2)
        g_now = out->QuadPart;
    return r;
}

#else

pthread_t g_game_thread{}; // written on the game thread before g_stage leaves kOff
constexpr std::int64_t g_units_per_sec = kNsPerSec;

bool on_game_thread()
{
    return pthread_equal(pthread_self(), g_game_thread) != 0;
}
void mark_game_thread()
{
    g_game_thread = pthread_self();
}

std::int64_t real_ns()
{
    timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::int64_t>(ts.tv_sec) * kNsPerSec + ts.tv_nsec;
}

void sleep_until(std::int64_t when)
{
    const timespec ts{static_cast<time_t>(when / kNsPerSec), static_cast<long>(when % kNsPerSec)};
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
}
void yield()
{
    usleep(50);
}

bool launched_with_render_cap()
{
    char buf[2048] = {};
    const int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    for (ssize_t i = 0; i < n; i += static_cast<ssize_t>(std::strlen(buf + i)) + 1)
        if (std::strcmp(buf + i, "-max-render-fps") == 0)
            return true;
    return false;
}

Read classify(const void *ret);

int hooked_clock(clockid_t id, timespec *ts)
{
    const Read read = (id == CLOCK_MONOTONIC && ts != nullptr) ? classify(TAS_RETURN_ADDRESS()) : Read::Real;
    if (read == Read::Virtual)
    {
        // The game's reader subtracts its start time field by field without normalising, so
        // any timespec for the right instant works.
        ts->tv_sec = static_cast<time_t>(g_now / kNsPerSec);
        ts->tv_nsec = static_cast<long>(g_now % kNsPerSec);
        return 0;
    }
    const int r = ::clock_gettime(id, ts);
    if (read == Read::Watched && ++g_watched == 2)
        g_now = static_cast<std::int64_t>(ts->tv_sec) * kNsPerSec + ts->tv_nsec;
    return r;
}

#endif

// Only the frame loop's reads on the game thread get virtual time. Every other thread and
// caller of the import stays on the real clock.
Read classify(const void *ret)
{
    const int stage = g_stage.load(std::memory_order_acquire);
    if (stage == kOff || !on_game_thread() || reinterpret_cast<std::uintptr_t>(ret) - g_loop.time_lo >= g_loop.time_len)
        return Read::Real;
    return (stage == kWatching) ? Read::Watched : Read::Virtual;
}

// `ticks` ticks at `rate` per second, in a clock counting `per_sec` per second, rounded up.
// The result is never short of the engine's own steps and never a whole count ahead. No
// product here overflows 64 bits.
constexpr std::int64_t units_after(std::uint64_t ticks, std::int64_t per_sec, std::uint32_t rate)
{
    const std::uint64_t part = ticks % rate * static_cast<std::uint64_t>(per_sec);
    return static_cast<std::int64_t>(ticks / rate) * per_sec + static_cast<std::int64_t>((part + rate - 1) / rate);
}
static_assert(units_after(1, 10000000, 120) == 83334 && units_after(2, 10000000, 120) == 166667 && units_after(3, 10000000, 120) == 250000);
static_assert(units_after(120, 1000000000, 120) == 1000000000 && units_after(1, 1000000000, 120) == 8333334);
static_assert(units_after(120ull * 86400 * 36500 + 1, 1000000000, 120) == 86400ll * 36500 * 1000000000 + 8333334);

void give_up(const char *why)
{
    g_refusal = why;
    tas::plog("vclock: %s, so the loop is left alone and no movie plays", why);
}

// Advances virtual time by one tick. A change of tick rate restarts the count from here.
void advance()
{
    if (g_rate != g_fps)
    {
        g_base = g_now;
        g_ticks = 0;
        g_rate = g_fps;
    }
    g_now = g_base + units_after(++g_ticks, g_units_per_sec, g_rate);
}

// Blocks until the renderer has taken most of what earlier iterations queued. The loop
// queues command lists into a ring without checking for room, and only a drawn frame
// throttles it. A renderer that does not catch up in five seconds ends draw skipping for the
// session.
void wait_for_renderer()
{
    if (!g_loop.can_skip)
        return;
    const std::int64_t give_up_at = real_ns() + 5 * kNsPerSec;
    while (g_loop.render_queue[1] > kMaxQueued || (g_loop.fence_pool != nullptr && g_loop.fence_pool[kFenceCount] < kMinFences))
    {
        if (real_ns() > give_up_at)
        {
            tas::plog("vclock: the renderer did not catch up in 5 seconds (%llu lists queued), so every iteration is drawn from here on",
                      static_cast<unsigned long long>(g_loop.render_queue[1]));
            g_loop.can_skip = false;
            return;
        }
        yield();
    }
}

// Advances the schedule by one tick of paced playback. True when this iteration is on time
// and draws, false when it is late and skips the draw.
bool on_schedule()
{
    const std::int64_t now = real_ns();
    // No debt is carried into playback.
    if (!g_was_playing)
        g_deadline = now;
    g_was_playing = true;
    g_deadline += static_cast<std::int64_t>(static_cast<double>(kNsPerSec) / (g_fps * g_now_doing.rate));
    if (g_deadline < now - kMaxDebtNs)
        g_deadline = now - kMaxDebtNs;
    if (now > g_deadline && g_skips < kMaxSkips)
    {
        ++g_skips;
        return false;
    }
    g_skips = 0;
    return true;
}

// Once per iteration, with or without a step. The clock read that sized this iteration has
// already happened, so moving the clock here sizes the next one.
void update(float dt)
{
    g_game_update(dt);

    const int stage = g_stage.load(std::memory_order_relaxed);
    if (stage == kOff || g_refusal != nullptr)
        return;
    if (stage == kWatching && g_watched < 2)
    {
        if (++g_watch_iterations == kWatchLimit)
            give_up("the loop did not read the clock through the function found for it in 600 iterations");
        return;
    }
    if (stage == kWatching)
    {
        // g_now is this iteration's top-of-loop read. From here every iteration is sized by
        // what is added to it below.
        g_stage.store(kEngaged, std::memory_order_release);
        g_first_iteration = true;
        g_rate = 0;
        tas::plog("vclock: engaged, target %u Hz on a clock of %lld units a second", g_fps, static_cast<long long>(g_units_per_sec));
    }

    if (g_now_doing.pace != Pace::Play)
        g_was_playing = false;

    g_next = g_frame();
    if (g_next.pace != Pace::Hold)
        advance();
}

// Takes back what the loop counted for a frame that will not be drawn. False when the count
// is not what it must be here. Then nothing is touched and the frame is drawn.
bool skip_draw()
{
    if (*g_loop.render_waits != 1)
    {
        g_loop.can_skip = false;
        tas::plog("vclock: the render wait count reads %lld where it has to read 1, so no more draws are skipped",
                  static_cast<long long>(*g_loop.render_waits));
        return false;
    }
    // The loop counts one frame owed by the renderer at the top of every iteration and waits
    // for it at the top of a later one. Only this thread touches the count.
    --*g_loop.render_waits;
    // No present will signal the latency handle, so the next top must not wait on it.
    if (g_loop.latency_wait != nullptr && *g_loop.latency_wait == 1)
    {
        *g_loop.latency_wait = 0;
        g_latency_held = true;
    }
    ++g_skipped;
    return true;
}

// Counts the iteration that is ending and checks it ran the steps it was asked for.
void count_iteration()
{
    ++g_iterations;
    const std::uint32_t asked = (g_now_doing.pace == Pace::Hold) ? 0 : 1;
    if (asked == 0)
        ++g_held;
    if (g_steps != asked && ++g_unexpected <= 20)
        tas::plog("vclock: iteration %llu ran %u steps where %u were asked for", static_cast<unsigned long long>(g_iterations), g_steps, asked);
}

// The last callback of an iteration.
void render()
{
    const int stage = g_stage.load(std::memory_order_relaxed);
    if (g_draw || !skip_draw())
    {
        if (g_latency_held)
        {
            *g_loop.latency_wait = 1;
            g_latency_held = false;
        }
        g_game_render();
        g_last_draw_ns = real_ns();
    }

    wait_for_renderer();

    if (stage == kOff)
    {
        mark_game_thread();
        g_watched = 0;
        g_stage.store(kWatching, std::memory_order_release);
    }
    else if (stage == kWatching || g_first_iteration)
    {
        // Iterations up to and including the takeover are sized against real time and not
        // counted.
        g_first_iteration = false;
    }
    else
    {
        count_iteration();
    }
    const Pace was = g_now_doing.pace;
    g_now_doing = g_next;
    g_steps = 0;
    g_draw = true; // an iteration with no step always draws

    if (stage != kEngaged)
        return;
    if (was == Pace::Play && real_ns() < g_deadline)
        sleep_until(g_deadline);
    else if (was == Pace::Hold)
        sleep_until(real_ns() + kHoldNs);
}

// Finds and proves the frame loop, then takes over its clock and two of its callbacks.
void take_over(const void *caller)
{
    loopfind::Loop loop;
    if (const char *why = loopfind::find(caller, loop))
        return give_up(why);
    // The replacement passes everything through until the game thread is identified.
    g_loop = loop;
    if (!gameaddr::set_import(loop.clock_import, reinterpret_cast<void *>(&hooked_clock)))
        return give_up("the clock import could not be written");
    g_game_update = reinterpret_cast<UpdateFn>(loop.slot[1]);
    g_game_render = reinterpret_cast<RenderFn>(loop.slot[2]);
    loop.slot[1] = reinterpret_cast<void *>(&update);
    loop.slot[2] = reinterpret_cast<void *>(&render);
    g_swapped = true;
}

} // namespace

void init(FrameFn frame)
{
    g_frame = frame;
    if (launched_with_render_cap())
        give_up("the game was launched with -max-render-fps");
}

const char *refusal()
{
    return g_refusal;
}

std::uint32_t tick_rate()
{
    return g_fps;
}

void set_tick_rate(std::uint32_t fps)
{
    g_fps = fps;
}

const loopfind::Loop *loop()
{
    return g_swapped ? &g_loop : nullptr;
}

bool drawing()
{
    return g_draw;
}

void on_fixed_update(const void *caller, float dt)
{
    if (g_refusal != nullptr)
        return;
    const float fps = (dt > 0.0f) ? 1.0f / dt : 0.0f;
    g_fps = (fps >= 30.0f && fps <= 480.0f) ? static_cast<std::uint32_t>(fps + 0.5f) : 120;
    if (!g_swapped)
    {
        take_over(caller);
        if (!g_swapped)
            return;
    }
    // Whether this iteration draws is decided on its step, before anything is drawn. A seek
    // draws when kSeekDrawNs has passed since the last draw. Paced playback draws when on schedule.
    if (++g_steps == 1 && g_stage.load(std::memory_order_relaxed) == kEngaged)
    {
        if (g_now_doing.pace == Pace::Seek)
            g_draw = !g_loop.can_skip || real_ns() - g_last_draw_ns > kSeekDrawNs;
        else if (g_now_doing.pace == Pace::Play)
            g_draw = on_schedule() || !g_loop.can_skip;
    }
}

bool stepped()
{
    return g_steps > 0;
}

void report()
{
    if (!g_swapped)
        return;
    tas::plog("vclock: %llu iterations, %llu held, %llu draws skipped, %llu ran a step count other than the one asked for",
              static_cast<unsigned long long>(g_iterations), static_cast<unsigned long long>(g_held), static_cast<unsigned long long>(g_skipped),
              static_cast<unsigned long long>(g_unexpected));
}

} // namespace tas::vclock
