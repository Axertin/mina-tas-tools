#include "overlay.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>

#include "MinaModAPI.h"
#include "MinaModEnums.h"
#include "log.hpp"
#include "movie.hpp"
#include "probes.hpp"
#include "text.hpp"
#include "transport.hpp"
#include "vclock.hpp"

namespace tas::overlay
{
namespace
{

MinaModAPI *g_mm = nullptr;
bool g_font = false;

// A point relative to a top corner. The draw space has its origin at screen centre, +y up.
// sx is -1 for the left edge and +1 for the right. dx runs right from that edge, dy down
// from the top.
MM_Vec3 corner(float sx, float dx, float dy)
{
    std::uint32_t w = 0, h = 0;
    if (g_mm->GetScreenResolution != nullptr)
        g_mm->GetScreenResolution(&w, &h);
    return MM_Vec3{sx * static_cast<float>(w) * 0.5f + dx, static_cast<float>(h) * 0.5f - dy, 0.0f};
}

// Text with a black copy offset underneath, so it reads over the scene.
void shadowed(ycDrawUtil *dd, const char *text, MM_Color color, MM_Vec3 pos, float size)
{
    MM_Vec3 under = pos;
    under.x += 2.0f;
    under.y -= 2.0f;
    g_mm->DebugDrawText(dd, text, MM_Color{0, 0, 0, 255}, under, size);
    g_mm->DebugDrawText(dd, text, color, pos, size);
}

// Filled when held, outlined when not.
void button(ycDrawUtil *dd, MM_Vec3 c, float w, float h, bool held)
{
    const MM_Color on{120, 220, 255, 255};
    const MM_Color off{110, 110, 110, 255};
    if (held)
        g_mm->DebugDrawRectSolid(dd, c, w, h, on, true);
    else
        g_mm->DebugDrawRect(dd, c, w, h, off, true);
}

// The pad as a controller diagram in the top-right corner, with the held buttons' names under it.
void draw_pad(ycDrawUtil *dd, const Pad &pad)
{
    const auto held = [&](int bit) { return (pad.buttons & (1ull << bit)) != 0; };

    // Panel-local coordinates, x right and y down, in the top-right corner. The game keeps its
    // own counters along the bottom edge.
    const float width = 250.0f;
    const float margin = 16.0f;
    const auto pos = [&](float dx, float dy) { return corner(1.0f, dx - width - margin, margin + dy); };

    // Shoulders.
    button(dd, pos(30.0f, 12.0f), 44.0f, 13.0f, held(YC_INPUT_L1));
    button(dd, pos(215.0f, 12.0f), 44.0f, 13.0f, held(YC_INPUT_R1));
    button(dd, pos(30.0f, 30.0f), 44.0f, 13.0f, held(YC_INPUT_L2));
    button(dd, pos(215.0f, 30.0f), 44.0f, 13.0f, held(YC_INPUT_R2));

    // Dpad.
    const float d = 17.0f;
    button(dd, pos(40.0f, 58.0f), d, d, held(YC_INPUT_DPAD_UP));
    button(dd, pos(40.0f, 94.0f), d, d, held(YC_INPUT_DPAD_DOWN));
    button(dd, pos(22.0f, 76.0f), d, d, held(YC_INPUT_DPAD_LEFT));
    button(dd, pos(58.0f, 76.0f), d, d, held(YC_INPUT_DPAD_RIGHT));

    // Left stick: a box with a dot at the analog value, coloured when the stick is clicked.
    const MM_Color frame{110, 110, 110, 255};
    const MM_Vec3 stick = pos(125.0f, 88.0f);
    g_mm->DebugDrawRect(dd, stick, 44.0f, 44.0f, frame, true);
    MM_Vec3 dot = stick;
    dot.x += static_cast<float>(pad.lx) / 32767.0f * 18.0f;
    dot.y += static_cast<float>(pad.ly) / 32767.0f * 18.0f;
    g_mm->DebugDrawRectSolid(dd, dot, 9.0f, 9.0f, held(YC_INPUT_L3) ? MM_Color{255, 190, 50, 255} : MM_Color{200, 200, 200, 255}, true);

    // Face buttons, in the Xbox diamond the game's prompts use.
    const float f = 21.0f;
    button(dd, pos(207.0f, 58.0f), f, f, held(YC_INPUT_BPAD_UP));    // Y
    button(dd, pos(207.0f, 94.0f), f, f, held(YC_INPUT_BPAD_DOWN));  // A
    button(dd, pos(186.0f, 76.0f), f, f, held(YC_INPUT_BPAD_LEFT));  // X
    button(dd, pos(228.0f, 76.0f), f, f, held(YC_INPUT_BPAD_RIGHT)); // B

    const MM_Color label{230, 230, 230, 255};
    const float ls = 17.0f;
    MM_Vec3 p = pos(202.0f, 63.0f);
    g_mm->DebugDrawText(dd, "Y", label, p, ls);
    p = pos(202.0f, 99.0f);
    g_mm->DebugDrawText(dd, "A", label, p, ls);
    p = pos(181.0f, 81.0f);
    g_mm->DebugDrawText(dd, "X", label, p, ls);
    p = pos(223.0f, 81.0f);
    g_mm->DebugDrawText(dd, "B", label, p, ls);

    // Select and start.
    button(dd, pos(105.0f, 40.0f), 24.0f, 11.0f, held(YC_INPUT_SELECT));
    button(dd, pos(142.0f, 40.0f), 24.0f, 11.0f, held(YC_INPUT_START));

    // Held button names, as a movie writes them.
    char names[128];
    tas::button_names(pad.buttons, names, sizeof(names));
    shadowed(dd, (names[0] != '\0') ? names : "(neutral)", MM_Color{200, 200, 200, 255}, pos(10.0f, 128.0f), 20.0f);
}

ycDrawUtil *layer()
{
    return (g_mm->GetDebugDraw != nullptr) ? g_mm->GetDebugDraw("Hud") : nullptr;
}

} // namespace

void init(MinaModAPI *mm)
{
    g_mm = mm;
    // DebugDrawText draws nothing unless the mod ships data/debugdraw.font.yc.
    if (mm->CreateFileRef == nullptr)
    {
        tas::logf(tas::Level::Error, "overlay: CreateFileRef unavailable, no text will draw");
        return;
    }
    ycFileRefBase *ref = mm->CreateFileRef("debugdraw.font.yc");
    g_font = (ref != nullptr) && mm->FileRefWaitForLoaded(ref);
    tas::logf(g_font ? tas::Level::Info : tas::Level::Error, "overlay: font %s", g_font ? "loaded" : "failed to load");
    if (ref != nullptr)
        mm->DestroyFileRef(ref);
}

void redraw(const transport::Status &st)
{
    // A ycDrawUtil keeps its page lists as a count at +0xc8 and an array at +0xc0 of 0x18-byte
    // entries. The third word of each is the page to commit. Known for the revisions in
    // probes::kKnownRevisions.
    constexpr std::size_t kLists = 0xc0, kCount = 0xc8, kStride = 0x18, kPage = 0x10;
    const loopfind::Loop *loop = vclock::loop();
    auto *base = reinterpret_cast<char *>(layer());
    if (loop == nullptr || loop->layer_reset == nullptr || loop->layer_commit == nullptr || base == nullptr)
        return;
    if (!probes::layouts_known())
    {
        static bool told = false;
        if (!told)
            transport::notice(fmt("the overlay is not redrawn while the game is stopped, because that goes through a layout read from other "
                                  "game revisions and this is revision %u",
                                  probes::revision()));
        told = true;
        return;
    }
    const auto count = [&] { return *reinterpret_cast<std::uint64_t *>(base + kCount); };
    if (count() > 64)
        return;
    loop->layer_reset(base);
    draw(st);
    for (std::uint64_t i = 0; i < count(); ++i)
    {
        char *lists = *reinterpret_cast<char **>(base + kLists);
        void *page = *reinterpret_cast<void **>(lists + kPage + i * kStride);
        if (page != nullptr)
            loop->layer_commit(base, page);
    }
}

void draw(const transport::Status &st)
{
    if (!st.overlay || !g_font || g_mm->DebugDrawText == nullptr)
        return;
    ycDrawUtil *dd = layer();
    if (dd == nullptr)
        return;

    using transport::Mode;
    const MM_Color white{255, 255, 255, 255};
    const MM_Color dim{150, 150, 150, 255};
    const MM_Color amber{255, 190, 50, 255};
    const MM_Color red{255, 110, 110, 255};
    const bool stopped = st.mode == Mode::Paused || st.mode == Mode::Held;
    const MM_Color accent = st.recording ? red : stopped ? amber : MM_Color{120, 220, 255, 255};

    // Text extends upward from its position, so the first line sits a full line height down.
    float y = 48.0f;
    const float step = 34.0f;
    const float size = 26.0f;
    char line[200];
    const auto put = [&](const char *text, MM_Color color)
    {
        shadowed(dd, text, color, corner(-1.0f, 12.0f, y), size);
        y += step;
    };

    snprintf(line, sizeof(line), "TAS %s   tick %llu   movie %llu", st.state.c_str(), static_cast<unsigned long long>(st.tick),
             static_cast<unsigned long long>(st.movie_tick));
    put(line, accent);
    if (st.rate != 1.0 || st.recording)
    {
        snprintf(line, sizeof(line), "rate x%.2f", st.rate);
        put(line, amber);
    }
    if (stopped && !st.reason.empty())
    {
        snprintf(line, sizeof(line), "stopped: %s", st.reason.c_str());
        put(line, amber);
    }
    if (!st.note.empty())
        put(st.note.c_str(), dim);

    for (std::size_t i = 0; i < st.errors.size() && i < 4; ++i)
        put(st.errors[i].c_str(), red);
    if (st.errors.size() > 4)
    {
        snprintf(line, sizeof(line), "and %llu more errors. The movie on screen is the last one that parsed.",
                 static_cast<unsigned long long>(st.errors.size() - 4));
        put(line, red);
    }

    if (st.mode != Mode::NoMovie)
    {
        // Basename only: included files have long absolute paths.
        snprintf(line, sizeof(line), "%s:%u   step %llu/%llu   %u left", std::filesystem::path(st.file).filename().string().c_str(), st.line,
                 static_cast<unsigned long long>(st.pc), static_cast<unsigned long long>(st.steps), st.remaining);
        put(line, white);
        y += step * 0.2f;
        // A recording shows what it is writing, the open line last. A movie shows what comes next.
        for (std::size_t i = 0; i < st.recorded.size(); ++i)
            put(st.recorded[i].c_str(), (i + 1 == st.recorded.size()) ? accent : dim);
        for (std::size_t i = 0; i < st.upcoming.size() && !st.recording; ++i)
            put(st.upcoming[i].c_str(), (i == 0) ? accent : dim);
        y += step * 0.4f;
    }
    put("F5 play/pause  F6 step  F7 restart  F8 overlay  F9 record  F10 room start  F12 fast forward", dim);

    if (st.mode != Mode::NoMovie && g_mm->DebugDrawRect != nullptr && g_mm->DebugDrawRectSolid != nullptr)
        draw_pad(dd, st.pad);
}

} // namespace tas::overlay
