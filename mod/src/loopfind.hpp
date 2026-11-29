#pragma once

#include <cstdint>

// Finds the game's frame loop from the stack of its FixedUpdate hook. Each address is
// proved before it is returned. Writes nothing to the game.
namespace tas::loopfind
{

struct Loop
{
    // The loop's callback table: FixedUpdate, Update, Render.
    void **slot = nullptr;
    // The import the loop's clock reader calls, and the reader's extent.
    void **clock_import = nullptr;
    std::uintptr_t time_lo = 0;
    std::uintptr_t time_len = 0;

    // For skipping a draw: the count of frames the renderer owes the loop, and the ring that
    // carries command lists to the renderer. The ring's second word is how many are waiting.
    std::int64_t *render_waits = nullptr;
    const volatile std::uint64_t *render_queue = nullptr;
    // Vulkan only: the ring of free fences. Its seventh word is the count.
    const volatile std::int64_t *fence_pool = nullptr;
    // D3D12 only: the byte that makes the top of the loop wait on the swap chain's latency
    // handle. Only a present signals that handle.
    std::uint8_t *latency_wait = nullptr;
    bool can_skip = false;

    // ycDrawUtil::Reset() and ycDrawUtil::Commit(Page *), null when not found.
    void (*layer_reset)(void *) = nullptr;
    void (*layer_commit)(void *, void *) = nullptr;
};

// `caller` is an address inside Game::FixedUpdate. Must run on that hook's stack. Returns
// null on success with `out` filled, else what could not be proved.
const char *find(const void *caller, Loop &out);

} // namespace tas::loopfind
