#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// The address the current function returns to.
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#pragma intrinsic(_ReturnAddress)
#define TAS_RETURN_ADDRESS() _ReturnAddress()
#else
#define TAS_RETURN_ADDRESS() __builtin_return_address(0)
#endif

// Finds addresses in the game's executable that the mod ABI does not hand out. Uses the
// unwind tables (`.eh_frame_hdr` on Linux, `.pdata` through RtlLookupFunctionEntry on
// Windows), which map any address inside a function to that function's extent. Searches
// start from a hook callback's return address, which is inside the dispatching function.
namespace tas::gameaddr
{

// Entry of the function containing `interior`, null if none. `end` gets one past the
// function.
const void *function_containing(const void *interior, const void **end = nullptr);

// The unwind range around `interior`. For a split function this is one fragment, not the
// whole function.
bool extent(const void *interior, const std::uint8_t **lo, const std::uint8_t **hi);

// One past the last unwind range that belongs to the function entered at `entry`.
const std::uint8_t *function_end(const std::uint8_t *entry);

// True if [p, p + n) lies in that part of the loaded executable.
enum class Part
{
    Any,
    Writable,
    Code,
};
bool in_image(const void *p, std::size_t n, Part part);

// Address of a name in the executable's symbol table. Null if absent, always on Windows.
const void *symbol(const char *name);

// The slot the executable's calls to an imported function go through, or null.
void **import_slot(const char *name);

// Stores `value` in an import slot, lifting write protection if there is any.
bool set_import(void **slot, void *value);

// Return addresses up the stack, innermost first. The first few belong to the mod.
std::size_t stack(const void **frames, std::size_t max);

// Target of a rip-relative operand. `disp` is the 32-bit displacement, `tail` the count of
// immediate bytes after it.
inline const std::uint8_t *rip_target(const std::uint8_t *disp, std::size_t tail = 0)
{
    std::int32_t d = 0;
    std::memcpy(&d, disp, sizeof(d));
    return disp + 4 + tail + d;
}

// True for `lea r64, [rip + disp32]` and, with opcode 0x8B, `mov r64, [rip + disp32]`.
inline bool rip_insn(const std::uint8_t *p, std::uint8_t opcode)
{
    return (p[0] == 0x48 || p[0] == 0x4C) && p[1] == opcode && (p[2] & 0xC7) == 0x05;
}

// Target of a `call rel32` at `p` if it is a function entry, else null. An E8 byte inside
// another instruction gives null.
const std::uint8_t *call_target(const std::uint8_t *p);

// True when code in [lo, hi) calls through `slot`, directly or through a one-jump stub.
bool calls_import(const std::uint8_t *lo, const std::uint8_t *hi, void *const *slot);

} // namespace tas::gameaddr
