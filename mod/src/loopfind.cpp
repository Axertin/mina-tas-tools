#include "loopfind.hpp"

#include <cstring>

#include "gameaddr.hpp"
#include "log.hpp"

namespace tas::loopfind
{
namespace
{

using gameaddr::call_target;
using gameaddr::in_image;
using gameaddr::Part;
using gameaddr::rip_insn;
using gameaddr::rip_target;

#if defined(_WIN32)
constexpr char kClockImport[] = "QueryPerformanceCounter";
#else
constexpr char kClockImport[] = "clock_gettime";
#endif

// The unwind range of the frame loop around its FixedUpdate call.
const std::uint8_t *g_loop_lo = nullptr;
const std::uint8_t *g_loop_hi = nullptr;
// The loop being filled in.
Loop *g = nullptr;

constexpr std::size_t kRingSlots = 32;

bool is_entry(const void *p)
{
    return p != nullptr && gameaddr::function_containing(p) == p;
}

// The count is one everywhere after the top of an iteration: the loop waits it down to
// zero there, then adds the frame it is about to owe.
//
// That store is the last thing before the loop's top clock read, either inline before the
// call or at the tail of a function called just before it.
std::int64_t *find_render_waits(const std::uint8_t **top_fn_lo, const std::uint8_t **top_fn_hi)
{
    std::int64_t *found = nullptr;
    int distinct = 0;
    for (const std::uint8_t *p = g_loop_lo + 7; p + 5 <= g_loop_hi; ++p)
    {
        if (reinterpret_cast<std::uintptr_t>(call_target(p)) != g->time_lo)
            continue;
        const std::uint8_t *store = nullptr, *lo = nullptr, *hi = nullptr;
        if (p[-7] == 0x48 && p[-6] == 0x89 && p[-5] == 0x05) // mov [rip + count], rax
        {
            store = p - 7;
        }
        else if (const std::uint8_t *fn = call_target(p - 5))
        {
            lo = fn;
            hi = gameaddr::function_end(fn);
            for (const std::uint8_t *q = lo; q + 7 <= hi; ++q)
                if (q[0] == 0x48 && q[1] == 0x89 && q[2] == 0x05)
                    store = q;
        }
        if (store == nullptr)
            continue;
        auto *count = reinterpret_cast<std::int64_t *>(const_cast<std::uint8_t *>(rip_target(store + 3)));
        if (!in_image(count, sizeof(*count), Part::Writable) || (*count != 0 && *count != 1))
            continue;
        if (count != found)
            ++distinct;
        found = count;
        *top_fn_lo = lo;
        *top_fn_hi = hi;
    }
    return (distinct == 1) ? found : nullptr;
}

// A ring has a head below the slot count, a count no larger than it, and a flag word of
// zero or one in every slot.
bool looks_like_ring(const std::uint8_t *q)
{
    if (!in_image(q, (2 + 3 * kRingSlots) * 8, Part::Writable))
        return false;
    std::uint64_t w[2 + 3 * kRingSlots];
    std::memcpy(w, q, sizeof(w));
    if (w[0] >= kRingSlots || w[1] > kRingSlots)
        return false;
    for (std::size_t i = 0; i < kRingSlots; ++i)
        if (w[2 + 3 * i] > 1)
            return false;
    return true;
}

// Finds the ring among the operands of [lo, hi): an address taken with a lea, also read at
// its first or second word, that looks like a ring.
const std::uint8_t *ring_in(const std::uint8_t *lo, const std::uint8_t *hi)
{
    for (const std::uint8_t *p = lo; p + 7 <= hi; ++p)
    {
        if (!rip_insn(p, 0x8D))
            continue;
        const std::uint8_t *q = rip_target(p + 3);
        for (const std::uint8_t *r = lo; r + 7 <= hi; ++r)
            if (rip_insn(r, 0x8B) && (rip_target(r + 3) == q || rip_target(r + 3) == q + 8) && looks_like_ring(q))
                return q;
    }
    return nullptr;
}

// The loop queues a command list right after Render returns, inline on one build and
// through a small function on the other.
const std::uint8_t *find_ring(const std::uint8_t *render_ret)
{
    constexpr std::ptrdiff_t kAfterRender = 0x90, kCalleeHead = 0x40;
    const std::uint8_t *hi = (g_loop_hi - render_ret > kAfterRender) ? render_ret + kAfterRender : g_loop_hi;
    if (const std::uint8_t *q = ring_in(render_ret, hi))
        return q;
    for (const std::uint8_t *p = render_ret; p + 5 <= hi; ++p)
        if (const std::uint8_t *fn = call_target(p))
            if (const std::uint8_t *q = ring_in(fn, fn + kCalleeHead))
                return q;
    return nullptr;
}

#if defined(_WIN32)
// Finds the byte tested just before the top-of-loop function waits on the swap chain's
// latency handle. False when the function waits with no such byte before it.
bool find_latency_wait(const std::uint8_t *lo, const std::uint8_t *hi)
{
    void **wait = gameaddr::import_slot("WaitForSingleObjectEx");
    if (wait == nullptr || lo == nullptr)
        return true;
    for (const std::uint8_t *p = lo; p + 6 <= hi; ++p)
    {
        if (p[0] != 0xFF || p[1] != 0x15 || rip_target(p + 2) != reinterpret_cast<const std::uint8_t *>(wait))
            continue;
        for (const std::uint8_t *q = p - 7; q >= lo && q > p - 0x40; --q)
        {
            if (q[0] != 0x80 || q[1] != 0x3D || q[6] != 0x00) // cmp byte [rip + flag], 0
                continue;
            auto *flag = const_cast<std::uint8_t *>(rip_target(q + 2, 1));
            if (!in_image(flag, 1, Part::Writable) || *flag > 1)
                return false;
            g->latency_wait = flag;
            return true;
        }
        return false;
    }
    return true;
}
#endif

// Reset is the first function the loop calls after Update. Game::FixedUpdate calls it
// three times, once per layer. Commit is the other function FixedUpdate calls three times
// that the loop also reaches between Update and Render, directly or one call down.
void find_layer_functions(const void *fixed, const std::uint8_t *update_ret, const std::uint8_t *render_site)
{
    const std::uint8_t *flo = nullptr, *fhi = nullptr;
    if (!gameaddr::extent(fixed, &flo, &fhi))
        return;
    const auto calls_from_fixed = [&](const std::uint8_t *fn)
    {
        int n = 0;
        for (const std::uint8_t *p = flo; p + 5 <= fhi; ++p)
            n += call_target(p) == fn;
        return n;
    };
    const std::uint8_t *reset = nullptr;
    for (const std::uint8_t *p = update_ret; p + 5 <= render_site && reset == nullptr; ++p)
        reset = call_target(p);
    if (reset == nullptr || calls_from_fixed(reset) < 3)
        return;

    const std::uint8_t *commit = nullptr;
    int found = 0;
    const auto consider = [&](const std::uint8_t *fn)
    {
        if (fn == nullptr || fn == reset || fn == commit || calls_from_fixed(fn) < 3)
            return;
        commit = fn;
        ++found;
    };
    for (const std::uint8_t *p = update_ret; p + 5 <= render_site; ++p)
    {
        const std::uint8_t *fn = call_target(p);
        if (fn == nullptr)
            continue;
        consider(fn);
        for (const std::uint8_t *q = fn; q < fn + 0x80; ++q)
            consider(call_target(q));
    }
    if (found != 1)
        return;
    g->layer_reset = reinterpret_cast<void (*)(void *)>(const_cast<std::uint8_t *>(reset));
    g->layer_commit = reinterpret_cast<void (*)(void *, void *)>(const_cast<std::uint8_t *>(commit));
}

// Return address of the frame running `fixed`. It is inside the frame loop.
const std::uint8_t *return_address_of(const void *fixed)
{
    const void *frames[32];
    const std::size_t depth = gameaddr::stack(frames, 32);
    const std::uint8_t *ret = nullptr;
    for (std::size_t i = 0; i + 1 < depth && fixed != nullptr; ++i)
        if (gameaddr::function_containing(frames[i]) == fixed)
            ret = static_cast<const std::uint8_t *>(frames[i + 1]);
    return ret;
}

// The clock reader is a function the loop calls directly that calls the import. Fills in
// its extent. Returns how many such functions the loop has, which must be one.
int find_clock_reader(void *const *clock)
{
    int readers = 0;
    for (const std::uint8_t *p = g_loop_lo; p + 5 <= g_loop_hi && clock != nullptr; ++p)
    {
        const std::uint8_t *fn = call_target(p), *lo = nullptr, *hi = nullptr;
        if (fn == nullptr || reinterpret_cast<std::uintptr_t>(fn) == g->time_lo || !gameaddr::extent(fn, &lo, &hi) || lo != fn ||
            !gameaddr::calls_import(lo, hi, clock))
            continue;
        g->time_lo = reinterpret_cast<std::uintptr_t>(lo);
        g->time_len = static_cast<std::uintptr_t>(hi - lo);
        ++readers;
    }
    return readers;
}

// Fills in what skipping a draw needs. Sets can_skip when all of it was found.
void find_skip_state(const std::uint8_t *render_ret)
{
    const std::uint8_t *top_lo = nullptr, *top_hi = nullptr;
    g->render_waits = find_render_waits(&top_lo, &top_hi);
    g->render_queue = reinterpret_cast<const volatile std::uint64_t *>(find_ring(render_ret));
#if defined(_WIN32)
    const bool renderer_known = find_latency_wait(top_lo, top_hi);
#else
    // The fence pool belongs to the Vulkan renderer and no code the loop reaches names it, so
    // it comes from the symbol table.
    g->fence_pool = static_cast<const volatile std::int64_t *>(gameaddr::symbol("_ZN12_GLOBAL__N_111s_fencePoolE"));
    const bool renderer_known = g->fence_pool != nullptr && in_image(const_cast<const std::int64_t *>(g->fence_pool), 7 * 8, Part::Writable);
#endif
    g->can_skip = g->render_waits != nullptr && g->render_queue != nullptr && renderer_known;
    if (g->can_skip)
        tas::plog("loop: draws can be skipped, wait count %p, command list ring %p, latency wait flag %p reading %d", static_cast<void *>(g->render_waits),
                  static_cast<const void *>(const_cast<const std::uint64_t *>(g->render_queue)), static_cast<void *>(g->latency_wait),
                  (g->latency_wait != nullptr) ? *g->latency_wait : -1);
    else
        tas::plog("loop: every iteration is drawn, because skipping one needs the render wait count (%p), the command list ring (%p) and the "
                  "renderer's own throttle (%s)",
                  static_cast<void *>(g->render_waits), static_cast<const void *>(const_cast<const std::uint64_t *>(g->render_queue)),
                  renderer_known ? "found" : "not found");
}

} // namespace

const char *find(const void *caller, Loop &out)
{
    out = Loop{};
    g = &out;
    const void *fixed = gameaddr::function_containing(caller);
    const std::uint8_t *ret = return_address_of(fixed);

    // The loop calls FixedUpdate through its callback table, so the instruction before the
    // return address names the table's slot. That slot must hold the function this hook runs
    // in. Update and Render are the next two slots.
    void **slot = nullptr;
    if (ret != nullptr && in_image(ret - 6, 6, Part::Code) && ret[-6] == 0xFF && ret[-5] == 0x15)
        slot = reinterpret_cast<void **>(const_cast<std::uint8_t *>(rip_target(ret - 4)));
    if (slot == nullptr || !in_image(slot, 3 * sizeof(*slot), Part::Writable) || slot[0] != fixed || !is_entry(slot[1]) || !is_entry(slot[2]))
        return "the caller of Game::FixedUpdate does not call it through a table slot that holds it";
    if (!gameaddr::extent(ret, &g_loop_lo, &g_loop_hi))
        return "the frame loop has no unwind range";

    const std::uint8_t *update_ret = nullptr, *render_site = nullptr;
    for (const std::uint8_t *p = g_loop_lo; p + 6 <= g_loop_hi; ++p)
    {
        if (p[0] != 0xFF || p[1] != 0x15)
            continue;
        if (rip_target(p + 2) == reinterpret_cast<const std::uint8_t *>(slot + 1))
            update_ret = p + 6;
        else if (rip_target(p + 2) == reinterpret_cast<const std::uint8_t *>(slot + 2))
            render_site = p;
    }
    if (update_ret == nullptr || render_site == nullptr)
        return "the frame loop does not call the table's Update and Render slots";

    void **clock = gameaddr::import_slot(kClockImport);
    if (find_clock_reader(clock) != 1)
        return "the frame loop does not have exactly one direct callee that reads the clock import";
    out.slot = slot;
    out.clock_import = clock;
    tas::plog("loop: table slot %p proved by its FixedUpdate entry, %s read through %p..%p", static_cast<void *>(slot), kClockImport,
              reinterpret_cast<void *>(out.time_lo), reinterpret_cast<void *>(out.time_lo + out.time_len));

    find_layer_functions(fixed, update_ret, render_site);
    if (out.layer_reset == nullptr)
        tas::plog("loop: the debug-draw Reset and Commit were not found, so the overlay is not redrawn between ticks");

    find_skip_state(render_site + 6);
    return nullptr;
}

} // namespace tas::loopfind
