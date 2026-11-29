#include "verify.hpp"

#include <cstddef>
#include <cstring>

#include "MinaModAPI.h"
#include "probes.hpp"
#include "text.hpp"

namespace tas::verify
{
namespace
{

MinaModAPI *g_mm = nullptr;
MM_Rtti g_entity_rtti{};
MM_Rtti g_anim_tile{};
MM_Rtti g_combat_core{};
std::uint64_t g_moon_boss = 0;

constexpr std::size_t kMaxNodes = 8192;
ycComponent *g_nodes[kMaxNodes];
std::size_t g_node_top = 0;

struct Dump
{
    std::string *out = nullptr;
    std::size_t nodes = 0;
};

// How much of an entity the hash takes.
enum class Take
{
    All,
    NoTransform, // placed from a tile layer's scroll offset
    Nothing      // a plain AnimTile, and everything under it
};

// Values as their bit patterns, then floats as decimals that read back to the same bits.
void append_bits(std::string &out, const char *key, const void *v, int n, bool decimals = true)
{
    std::uint32_t bits[4];
    float f[4];
    std::memcpy(bits, v, sizeof(bits[0]) * static_cast<std::size_t>(n));
    std::memcpy(f, v, sizeof(f[0]) * static_cast<std::size_t>(n));
    out += fmt(" %s=", key);
    for (int i = 0; i < n; ++i)
        out += fmt("%s%08X", i ? "," : "", static_cast<unsigned>(bits[i]));
    if (!decimals)
        return;
    out += fmt(" %s~", key);
    for (int i = 0; i < n; ++i)
        out += fmt("%s%.9g", i ? "," : "", static_cast<double>(f[i]));
}

void fold(std::uint64_t &hash, const void *data, std::size_t size)
{
    const std::uint64_t pair[2] = {hash, g_mm->Hash64(data, size)};
    hash = g_mm->Hash64(pair, sizeof(pair));
}

void end_line(Dump &dump, std::uint64_t hash)
{
    *dump.out += fmt(" hash=%016llX\n", static_cast<unsigned long long>(hash));
}

// One line of state from outside the scene graph: S, the value under its name, the hash.
void fold_state(std::uint64_t &hash, Dump &dump, const char *key, const void *v, int words, bool decimals)
{
    fold(hash, v, sizeof(std::uint32_t) * static_cast<std::size_t>(words));
    if (dump.out == nullptr)
        return;
    *dump.out += "S";
    append_bits(*dump.out, key, v, words, decimals);
    end_line(dump, hash);
}

void state(std::uint64_t &hash, Dump &dump)
{
    if (g_mm->GetRoomIndex != nullptr)
    {
        const std::uint32_t room = g_mm->GetRoomIndex();
        fold_state(hash, dump, "room", &room, 1, false);
    }
    if (const float *clock = probes::room_clock())
        fold_state(hash, dump, "room_clock", clock, 1, true);
    if (const std::uint32_t *rand = probes::find_rand_state())
        fold_state(hash, dump, "rand", rand, 4, false);
    const probes::Gates g = probes::gates();
    if (g.proved)
    {
        const std::int32_t sm[3] = {g.state, g.next_state, g.ticks_in_state};
        fold_state(hash, dump, "player_state", sm, 3, false);
    }
    // The timer's offset is a constant, so it is only read on known revisions.
    const float *control = probes::player_control_time();
    if (control != nullptr && probes::layouts_known())
        fold_state(hash, dump, "control_time", control, 1, true);
}

// The game's name for the component's type without spaces, or ? if it has none.
std::string type_name(ycComponent *c)
{
    std::string name = "?";
    if (g_mm->ComponentGetTypeName == nullptr)
        return name;
    const MM_StringRef s = g_mm->ComponentGetTypeName(c);
    if (s.str != nullptr && s.len > 0)
        name.assign(s.str, s.len);
    for (char &ch : name)
        if (ch <= ' ' || ch > '~')
            ch = '_';
    return name;
}

Take classify(ycComponent *const *parts, std::size_t count)
{
    Take take = Take::All;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (parts[i] == nullptr)
            continue;
        const std::uint64_t type = g_mm->ComponentGetType(parts[i]).typeId;
        if (type == g_anim_tile.typeId)
            return Take::Nothing;
        if (type == g_moon_boss || g_mm->ComponentIsa(parts[i], g_anim_tile))
            take = Take::NoTransform;
    }
    return take;
}

// The entity's own line and then its children. `hashed` is false under a plain AnimTile.
void traverse(ycEntity *entity, std::uint64_t &hash, std::uint32_t depth, Dump &dump, bool hashed)
{
    if (entity == nullptr || depth > 24)
        return;
    const std::size_t count = g_mm->EntityGetChildren(entity, nullptr, 0);
    if (g_node_top + count > kMaxNodes)
        return;
    ycComponent **slice = &g_nodes[g_node_top];
    g_node_top += count;
    g_mm->EntityGetChildren(entity, slice, count);

    const Take take = hashed ? classify(slice, count) : Take::Nothing;
    hashed = take != Take::Nothing;
    if (!hashed && dump.out == nullptr)
    {
        g_node_top -= count;
        return;
    }
    const auto line = [&](ycComponent *c, char kind, std::uint64_t type_id, std::uint32_t at)
    { *dump.out += fmt("%s%u %c %016llX %s", hashed ? "" : "- ", at, kind, static_cast<unsigned long long>(type_id), type_name(c).c_str()); };

    {
        auto *self = reinterpret_cast<ycComponent *>(entity);
        const std::uint64_t type_id = g_mm->ComponentGetType(self).typeId;
        const MM_Transform t = g_mm->EntityGetLocalTransform(entity);
        if (hashed)
            fold(hash, &type_id, sizeof(type_id));
        if (take == Take::All)
            fold(hash, &t, sizeof(t));
        if (dump.out != nullptr)
        {
            line(self, 'E', type_id, depth);
            append_bits(*dump.out, (take == Take::All) ? "r" : "vr", &t.r.x, 4);
            append_bits(*dump.out, (take == Take::All) ? "s" : "vs", &t.s.x, 3);
            append_bits(*dump.out, (take == Take::All) ? "t" : "vt", &t.t.x, 3);
            if (hashed)
                end_line(dump, hash);
            else
                *dump.out += "\n";
            dump.nodes += hashed;
        }
    }

    for (std::size_t i = 0; i < count; ++i)
    {
        ycComponent *c = slice[i];
        if (c == nullptr)
            continue;
        if (g_mm->ComponentIsa(c, g_entity_rtti))
        {
            traverse(reinterpret_cast<ycEntity *>(c), hash, depth + 1, dump, hashed);
            continue;
        }
        const std::uint64_t type_id = g_mm->ComponentGetType(c).typeId;
        const bool combat = g_mm->CombatCoreGetHealth != nullptr && g_mm->CombatCoreGetHealthMax != nullptr && g_mm->ComponentIsa(c, g_combat_core);
        const float hp[2] = {combat ? g_mm->CombatCoreGetHealth(c) : 0.0f, combat ? g_mm->CombatCoreGetHealthMax(c) : 0.0f};
        if (hashed)
        {
            fold(hash, &type_id, sizeof(type_id));
            if (combat)
                fold(hash, hp, sizeof(hp));
        }
        if (dump.out == nullptr)
            continue;
        line(c, 'C', type_id, depth + 1);
        if (combat)
            append_bits(*dump.out, "hp", hp, 2);
        if (hashed)
            end_line(dump, hash);
        else
            *dump.out += "\n";
        dump.nodes += hashed;
    }
    g_node_top -= count;
}

std::uint64_t walk(Dump &dump)
{
    std::uint64_t hash = 0;
    World *w = tas::probes::world();
    if (w == nullptr || g_mm->WorldGetGameRootEntity == nullptr)
        return hash;
    state(hash, dump);
    g_node_top = 0;
    traverse(g_mm->WorldGetGameRootEntity(w), hash, 0, dump, true);
    return hash;
}

MM_Rtti rtti(const char *name)
{
    MM_Rtti r{};
    r.typeId = g_mm->Hash64(name, std::strlen(name));
    return r;
}

} // namespace

void init(MinaModAPI *mm)
{
    g_mm = mm;
    g_entity_rtti = rtti("ycEntity");
    g_anim_tile = rtti("AnimTile");
    g_combat_core = rtti("CombatCore");
    g_moon_boss = rtti("MoonBoss").typeId;
}

std::uint64_t fingerprint()
{
    Dump none;
    return walk(none);
}

std::uint64_t fingerprint(std::string &lines, std::size_t &nodes)
{
    Dump dump;
    dump.out = &lines;
    const std::uint64_t hash = walk(dump);
    nodes = dump.nodes;
    return hash;
}

} // namespace tas::verify
