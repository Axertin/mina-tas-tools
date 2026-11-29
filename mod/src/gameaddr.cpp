#include "gameaddr.hpp"

#include <cstring>

#if defined(_WIN32)
#include <windows.h>
#else
#include <elf.h>
#include <execinfo.h>
#include <fcntl.h>
#include <link.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace tas::gameaddr
{
namespace
{

#if !defined(_WIN32)

struct MainModule
{
    std::uintptr_t base = 0;
    const ElfW(Phdr) *phdr = nullptr;
    int phnum = 0;
};

int find_main(struct dl_phdr_info *info, std::size_t, void *out)
{
    auto *m = static_cast<MainModule *>(out);
    m->base = static_cast<std::uintptr_t>(info->dlpi_addr);
    m->phdr = info->dlpi_phdr;
    m->phnum = info->dlpi_phnum;
    return 1; // the executable is reported first
}

const MainModule &main_module()
{
    static const MainModule cached = []
    {
        MainModule m;
        dl_iterate_phdr(&find_main, &m);
        return m;
    }();
    return cached;
}

// Load address of `.eh_frame_hdr`. Table entries are relative to it.
std::uintptr_t eh_frame_hdr()
{
    const MainModule &m = main_module();
    for (int i = 0; i < m.phnum; ++i)
        if (m.phdr[i].p_type == PT_GNU_EH_FRAME)
            return m.base + m.phdr[i].p_vaddr;
    return 0;
}

#else

const IMAGE_NT_HEADERS64 *nt_headers(std::uintptr_t *base)
{
    *base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(*base);
    return reinterpret_cast<const IMAGE_NT_HEADERS64 *>(*base + static_cast<std::uintptr_t>(dos->e_lfanew));
}

#endif

} // namespace

bool extent(const void *interior, const std::uint8_t **lo, const std::uint8_t **hi)
{
#if defined(_WIN32)
    DWORD64 base = 0;
    PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(interior), &base, nullptr);
    if (fn == nullptr)
        return false;
    const auto *entry = reinterpret_cast<const std::uint32_t *>(fn);
    *lo = reinterpret_cast<const std::uint8_t *>(static_cast<std::uintptr_t>(base) + entry[0]);
    *hi = reinterpret_cast<const std::uint8_t *>(static_cast<std::uintptr_t>(base) + entry[1]);
    return true;
#else
    const void *end = nullptr;
    const void *start = function_containing(interior, &end);
    *lo = static_cast<const std::uint8_t *>(start);
    *hi = static_cast<const std::uint8_t *>(end);
    return start != nullptr && end != nullptr && interior < end;
#endif
}

const std::uint8_t *function_end(const std::uint8_t *entry)
{
    const std::uint8_t *end = entry, *lo = nullptr, *hi = nullptr;
    for (int part = 0; part < 16 && extent(end, &lo, &hi) && function_containing(lo) == entry; ++part)
        end = hi;
    return end;
}

bool in_image(const void *p, std::size_t n, Part part)
{
    const auto at = reinterpret_cast<std::uintptr_t>(p);
#if defined(_WIN32)
    std::uintptr_t base = 0;
    const IMAGE_NT_HEADERS64 *nt = nt_headers(&base);
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    const DWORD want = (part == Part::Writable) ? IMAGE_SCN_MEM_WRITE : (part == Part::Code) ? IMAGE_SCN_MEM_EXECUTE : IMAGE_SCN_MEM_READ;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i)
    {
        const std::uintptr_t lo = base + sec[i].VirtualAddress;
        if ((sec[i].Characteristics & want) != 0 && at >= lo && at + n <= lo + sec[i].Misc.VirtualSize)
            return true;
    }
#else
    const MainModule &m = main_module();
    const ElfW(Word) want = (part == Part::Writable) ? PF_W : (part == Part::Code) ? PF_X : PF_R;
    for (int i = 0; i < m.phnum; ++i)
    {
        const std::uintptr_t lo = m.base + m.phdr[i].p_vaddr;
        if (m.phdr[i].p_type == PT_LOAD && (m.phdr[i].p_flags & want) != 0 && at >= lo && at + n <= lo + m.phdr[i].p_memsz)
            return true;
    }
#endif
    return false;
}

const void *symbol(const char *name)
{
    const void *found = nullptr;
#if !defined(_WIN32)
    const int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return nullptr;
    struct stat st{};
    void *map = (fstat(fd, &st) == 0) ? mmap(nullptr, static_cast<std::size_t>(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    close(fd);
    if (map == MAP_FAILED)
        return nullptr;
    const auto *file = static_cast<const unsigned char *>(map);
    const auto *eh = reinterpret_cast<const Elf64_Ehdr *>(file);
    const auto *sh = reinterpret_cast<const Elf64_Shdr *>(file + eh->e_shoff);
    for (unsigned s = 0; s < eh->e_shnum; ++s)
    {
        if (sh[s].sh_type != SHT_SYMTAB)
            continue;
        const auto *sym = reinterpret_cast<const Elf64_Sym *>(file + sh[s].sh_offset);
        const char *str = reinterpret_cast<const char *>(file + sh[sh[s].sh_link].sh_offset);
        for (std::size_t i = 0; i < sh[s].sh_size / sizeof(Elf64_Sym); ++i)
            if (std::strcmp(str + sym[i].st_name, name) == 0)
                found = reinterpret_cast<const void *>(main_module().base + sym[i].st_value);
    }
    munmap(map, static_cast<std::size_t>(st.st_size));
#else
    (void)name;
#endif
    return found;
}

void **import_slot(const char *name)
{
#if defined(_WIN32)
    std::uintptr_t base = 0;
    const IMAGE_NT_HEADERS64 *nt = nt_headers(&base);
    const IMAGE_DATA_DIRECTORY &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0)
        return nullptr;
    for (const auto *d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(base + dir.VirtualAddress); d->Name != 0; ++d)
    {
        if (d->OriginalFirstThunk == 0)
            continue;
        const auto *names = reinterpret_cast<const IMAGE_THUNK_DATA64 *>(base + d->OriginalFirstThunk);
        auto *slots = reinterpret_cast<void **>(base + d->FirstThunk);
        for (std::size_t i = 0; names[i].u1.AddressOfData != 0; ++i)
        {
            if ((names[i].u1.Ordinal & IMAGE_ORDINAL_FLAG64) != 0)
                continue;
            const auto *by_name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME *>(base + names[i].u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char *>(by_name->Name), name) == 0)
                return &slots[i];
        }
    }
    return nullptr;
#else
    // Walks the PLT relocations.
    const MainModule &m = main_module();
    const ElfW(Dyn) *dynamic = nullptr;
    for (int i = 0; i < m.phnum; ++i)
        if (m.phdr[i].p_type == PT_DYNAMIC)
            dynamic = reinterpret_cast<const ElfW(Dyn) *>(m.base + m.phdr[i].p_vaddr);
    if (dynamic == nullptr)
        return nullptr;
    std::uintptr_t jmprel = 0, symtab = 0, strtab = 0;
    std::size_t pltrelsz = 0;
    for (const ElfW(Dyn) *d = dynamic; d->d_tag != DT_NULL; ++d)
    {
        if (d->d_tag == DT_JMPREL)
            jmprel = d->d_un.d_ptr;
        else if (d->d_tag == DT_PLTRELSZ)
            pltrelsz = d->d_un.d_val;
        else if (d->d_tag == DT_SYMTAB)
            symtab = d->d_un.d_ptr;
        else if (d->d_tag == DT_STRTAB)
            strtab = d->d_un.d_ptr;
    }
    if (jmprel == 0 || symtab == 0 || strtab == 0)
        return nullptr;
    // glibc rewrites these to absolute addresses at load, musl leaves offsets. Accept either.
    auto absolute = [&](std::uintptr_t p) { return (p < m.base) ? p + m.base : p; };
    const auto *rel = reinterpret_cast<const ElfW(Rela) *>(absolute(jmprel));
    const auto *sym = reinterpret_cast<const ElfW(Sym) *>(absolute(symtab));
    const auto *str = reinterpret_cast<const char *>(absolute(strtab));
    for (std::size_t i = 0; i < pltrelsz / sizeof(ElfW(Rela)); ++i)
        if (std::strcmp(str + sym[ELF64_R_SYM(rel[i].r_info)].st_name, name) == 0)
            return reinterpret_cast<void **>(m.base + rel[i].r_offset);
    return nullptr;
#endif
}

bool set_import(void **slot, void *value)
{
#if defined(_WIN32)
    // The import table is in .rdata.
    DWORD old = 0;
    if (VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old) == 0)
        return false;
    *slot = value;
    VirtualProtect(slot, sizeof(*slot), old, &old);
    return true;
#else
    // .got.plt, which this executable leaves writable.
    if (!in_image(slot, sizeof(*slot), Part::Writable))
        return false;
    *slot = value;
    return true;
#endif
}

std::size_t stack(const void **frames, std::size_t max)
{
#if defined(_WIN32)
    return RtlCaptureStackBackTrace(0, static_cast<DWORD>(max), const_cast<void **>(frames), nullptr);
#else
    const int n = backtrace(const_cast<void **>(frames), static_cast<int>(max));
    return (n > 0) ? static_cast<std::size_t>(n) : 0;
#endif
}

const std::uint8_t *call_target(const std::uint8_t *p)
{
    if (p[0] != 0xE8)
        return nullptr;
    const std::uint8_t *t = rip_target(p + 1);
    return (function_containing(t) == t) ? t : nullptr;
}

bool calls_import(const std::uint8_t *lo, const std::uint8_t *hi, void *const *slot)
{
    const auto *want = reinterpret_cast<const std::uint8_t *>(slot);
    for (const std::uint8_t *p = lo; p + 6 <= hi; ++p)
    {
        // call [rip + slot]
        if (p[0] == 0xFF && p[1] == 0x15 && rip_target(p + 2) == want)
            return true;
        // call stub, where the stub is jmp [rip + slot]
        const std::uint8_t *t = (p[0] == 0xE8) ? rip_target(p + 1) : nullptr;
        if (t != nullptr && in_image(t, 6, Part::Code) && t[0] == 0xFF && t[1] == 0x25 && rip_target(t + 2) == want)
            return true;
    }
    return false;
}

const void *function_containing(const void *interior, const void **end)
{
    if (end != nullptr)
        *end = nullptr;
    if (interior == nullptr)
        return nullptr;
    const auto target = reinterpret_cast<std::uintptr_t>(interior);

#if defined(_WIN32)
    DWORD64 base = 0;
    PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(static_cast<DWORD64>(target), &base, nullptr);
    if (fn == nullptr)
        return nullptr;
    // Read as three raw words: mingw names the third field, MSVC puts it in an anonymous
    // union.
    const auto *entry = reinterpret_cast<const std::uint32_t *>(fn);
    // A hot/cold split function has one entry per fragment, and cold ones chain to the
    // parent. Bounded against a malformed chain.
    for (int hop = 0; hop < 8; ++hop)
    {
        const auto *unwind = reinterpret_cast<const unsigned char *>(static_cast<std::uintptr_t>(base) + entry[2]);
        if (((unwind[0] >> 3) & 0x1f) != 4) // UNW_FLAG_CHAININFO
            break;
        entry = reinterpret_cast<const std::uint32_t *>(unwind + 4u + 2u * ((unwind[2] + 1u) & ~1u));
    }
    if (end != nullptr)
        *end = reinterpret_cast<const void *>(static_cast<std::uintptr_t>(base) + entry[1]);
    return reinterpret_cast<const void *>(static_cast<std::uintptr_t>(base) + entry[0]);
#else
    const std::uintptr_t hdr = eh_frame_hdr();
    if (hdr == 0)
        return nullptr;
    const auto *h = reinterpret_cast<const unsigned char *>(hdr);
    // Only this layout is read: version 1, pcrel sdata4 frame pointer, udata4 count, datarel
    // sdata4 table.
    if (h[0] != 1 || h[1] != 0x1b || h[2] != 0x03 || h[3] != 0x3b)
        return nullptr;
    std::uint32_t count = 0;
    std::memcpy(&count, h + 8, sizeof(count)); // past the version block and the eh_frame pointer
    if (count == 0)
        return nullptr;
    const unsigned char *table = h + 12;
    auto start_of = [&](std::uint32_t i)
    {
        std::int32_t rel = 0;
        std::memcpy(&rel, table + 8 * static_cast<std::size_t>(i), sizeof(rel));
        return hdr + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(rel));
    };
    if (target < start_of(0))
        return nullptr;
    // Binary search for the last entry starting at or below the target.
    std::uint32_t lo = 0, hi = count - 1;
    while (lo < hi)
    {
        const std::uint32_t mid = lo + (hi - lo + 1) / 2;
        if (start_of(mid) <= target)
            lo = mid;
        else
            hi = mid - 1;
    }
    if (end != nullptr && lo + 1 < count)
        *end = reinterpret_cast<const void *>(start_of(lo + 1));
    return reinterpret_cast<const void *>(start_of(lo));
#endif
}

} // namespace tas::gameaddr
