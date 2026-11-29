#include "record.hpp"

#include <cstdlib>

#include "MinaModEnums.h"
#include "text.hpp"

namespace tas::record
{
namespace
{

struct NamedKey
{
    const char *name;
    int key;
};

#define TAS_KEY(n) {#n, YC_KEY_##n}

const NamedKey kKeys[] = {
    TAS_KEY(A),
    TAS_KEY(B),
    TAS_KEY(C),
    TAS_KEY(D),
    TAS_KEY(E),
    TAS_KEY(F),
    TAS_KEY(G),
    TAS_KEY(H),
    TAS_KEY(I),
    TAS_KEY(J),
    TAS_KEY(K),
    TAS_KEY(L),
    TAS_KEY(M),
    TAS_KEY(N),
    TAS_KEY(O),
    TAS_KEY(P),
    TAS_KEY(Q),
    TAS_KEY(R),
    TAS_KEY(S),
    TAS_KEY(T),
    TAS_KEY(U),
    TAS_KEY(V),
    TAS_KEY(W),
    TAS_KEY(X),
    TAS_KEY(Y),
    TAS_KEY(Z),
    TAS_KEY(0),
    TAS_KEY(1),
    TAS_KEY(2),
    TAS_KEY(3),
    TAS_KEY(4),
    TAS_KEY(5),
    TAS_KEY(6),
    TAS_KEY(7),
    TAS_KEY(8),
    TAS_KEY(9),
    TAS_KEY(UP),
    TAS_KEY(DOWN),
    TAS_KEY(LEFT),
    TAS_KEY(RIGHT),
    TAS_KEY(SPACE),
    TAS_KEY(RETURN),
    TAS_KEY(TAB),
    TAS_KEY(BACKSPACE),
    TAS_KEY(ESCAPE),
    TAS_KEY(DELETE),
    TAS_KEY(INSERT),
    TAS_KEY(HOME),
    TAS_KEY(END),
    TAS_KEY(PAGEUP),
    TAS_KEY(PAGEDOWN),
    TAS_KEY(LSHIFT),
    TAS_KEY(RSHIFT),
    TAS_KEY(LCTRL),
    TAS_KEY(RCTRL),
    TAS_KEY(LALT),
    TAS_KEY(RALT),
    TAS_KEY(COMMA),
    TAS_KEY(PERIOD),
    TAS_KEY(SLASH),
    TAS_KEY(SEMICOLON),
    TAS_KEY(QUOTE),
    TAS_KEY(MINUS),
    TAS_KEY(EQUALS),
    TAS_KEY(BACKSLASH),
    TAS_KEY(LEFTBRACKET),
    TAS_KEY(RIGHTBRACKET),
    TAS_KEY(BACKQUOTE),
    TAS_KEY(KP0),
    TAS_KEY(KP1),
    TAS_KEY(KP2),
    TAS_KEY(KP3),
    TAS_KEY(KP4),
    TAS_KEY(KP5),
    TAS_KEY(KP6),
    TAS_KEY(KP7),
    TAS_KEY(KP8),
    TAS_KEY(KP9),
    TAS_KEY(KP_ENTER),
    TAS_KEY(KP_PLUS),
    TAS_KEY(KP_MINUS),
    TAS_KEY(KP_PERIOD),
};

#undef TAS_KEY

// The button each key presses, as a mask, 0 for none.
struct Map
{
    std::uint64_t button[kKeyCount] = {};
    // The game's default keyboard layout: each action's two keys from kDefaultBindings in the
    // game binary, mapped to that action's first pad button.
    Map()
    {
        const auto set = [&](int bit, int key, int other = -1)
        {
            button[key] = 1ull << bit;
            if (other >= 0)
                button[other] = 1ull << bit;
        };
        set(YC_INPUT_DPAD_LEFT, YC_KEY_A, YC_KEY_LEFT);
        set(YC_INPUT_DPAD_RIGHT, YC_KEY_D, YC_KEY_RIGHT);
        set(YC_INPUT_DPAD_UP, YC_KEY_W, YC_KEY_UP);
        set(YC_INPUT_DPAD_DOWN, YC_KEY_S, YC_KEY_DOWN);
        set(YC_INPUT_BPAD_LEFT, YC_KEY_J);
        set(YC_INPUT_BPAD_RIGHT, YC_KEY_K);
        set(YC_INPUT_BPAD_UP, YC_KEY_L);
        set(YC_INPUT_BPAD_DOWN, YC_KEY_SPACE);
        set(YC_INPUT_L1, YC_KEY_LEFTBRACKET);
        set(YC_INPUT_R1, YC_KEY_RIGHTBRACKET);
        set(YC_INPUT_START, YC_KEY_RETURN);
        set(YC_INPUT_SELECT, YC_KEY_E);
        set(YC_INPUT_L2, YC_KEY_SEMICOLON);
        set(YC_INPUT_R2, YC_KEY_QUOTE);
    }
};
Map g_map;

} // namespace

std::int16_t quantise(std::int16_t v)
{
    if (v > -kDeadZone && v < kDeadZone)
        return 0;
    const int half = (v < 0) ? -kGrid / 2 : kGrid / 2;
    const int q = (v + half) / kGrid * kGrid;
    return static_cast<std::int16_t>((q > 32767) ? 32767 : (q < -32768) ? -32768 : q);
}

Pad real_pad(const Pad &raw, const Pad &wrote, const Pad &before)
{
    const auto axis = [](std::int16_t r, std::int16_t w, std::int16_t b) { return (r != w) ? r : b; };
    Pad p;
    p.buttons = (before.buttons & raw.buttons) | (raw.buttons & ~wrote.buttons);
    p.lx = axis(raw.lx, wrote.lx, before.lx);
    p.ly = axis(raw.ly, wrote.ly, before.ly);
    p.rx = axis(raw.rx, wrote.rx, before.rx);
    p.ry = axis(raw.ry, wrote.ry, before.ry);
    return p;
}

Step step(const Pad &pad, std::uint32_t ticks)
{
    Step s;
    s.frames = ticks;
    s.buttons = pad.buttons;
    s.lx = pad.lx;
    s.ly = pad.ly;
    s.rx = pad.rx;
    s.ry = pad.ry;
    if (pad.buttons == 0 && pad.lx == 0 && pad.ly == 0 && pad.rx == 0 && pad.ry == 0)
        s.cmd = Cmd::Wait;
    return s;
}

bool Rle::push(const Pad &p, Step &closed)
{
    const bool same = p.buttons == pad.buttons && p.lx == pad.lx && p.ly == pad.ly && p.rx == pad.rx && p.ry == pad.ry;
    if (ticks > 0 && same)
    {
        ++ticks;
        return false;
    }
    const bool ended = ticks > 0;
    if (ended)
        closed = step(pad, ticks);
    pad = p;
    ticks = 1;
    return ended;
}

std::string splice(const std::string &text, std::uint32_t before_line, const std::string &lines)
{
    const bool crlf = text.find("\r\n") != std::string::npos;
    std::string add;
    for (const char c : lines)
        add += (c == '\n' && crlf) ? "\r\n" : std::string(1, c);

    std::size_t at = 0;
    for (std::uint32_t line = 1; before_line != 0 && line < before_line && at != std::string::npos; ++line)
    {
        at = text.find('\n', at);
        if (at != std::string::npos)
            ++at;
    }
    if (before_line == 0 || at == std::string::npos || at >= text.size())
        return text + ((text.empty() || text.back() == '\n') ? "" : crlf ? "\r\n" : "\n") + add;
    return text.substr(0, at) + add + text.substr(at);
}

bool bind_key(const std::string &key, const std::string &button, std::string &why)
{
    int k = -1;
    const std::string name = upper(key);
    for (const NamedKey &n : kKeys)
        if (name == n.name)
            k = n.key;
    // A key not in the table goes by its index. A single digit is the key of that name.
    if (k < 0 && name.size() > 1)
    {
        char *end = nullptr;
        const long v = std::strtol(name.c_str(), &end, 10);
        if (*end == '\0' && v >= 0 && v < kKeyCount)
            k = static_cast<int>(v);
    }
    if (k < 0)
    {
        why = "unknown key '" + key + "'";
        return false;
    }
    if (button.empty() || upper(button) == "NONE")
    {
        g_map.button[k] = 0;
        return true;
    }
    const int bit = button_bit(button);
    if (bit < 0)
    {
        why = "unknown button '" + button + "'";
        return false;
    }
    g_map.button[k] = 1ull << bit;
    return true;
}

std::uint64_t buttons(const std::uint32_t *keys_down)
{
    std::uint64_t out = 0;
    for (int k = 0; k < kKeyCount; ++k)
        if ((keys_down[k / 32] >> (k % 32) & 1u) != 0)
            out |= g_map.button[k];
    return out;
}

} // namespace tas::record
