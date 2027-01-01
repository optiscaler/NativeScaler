#include "hooks/got_hook.hpp"
#include "core/log.hpp"

#include <cstdint>
#include <cstring>
#include <functional>
#include <string_view>
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>

namespace ns
{
namespace
{
#if defined(__x86_64__)
constexpr uint32_t kJumpSlot = R_X86_64_JUMP_SLOT, kGlobDat = R_X86_64_GLOB_DAT, kAbs64 = R_X86_64_64;
#elif defined(__aarch64__)
constexpr uint32_t kJumpSlot = R_AARCH64_JUMP_SLOT, kGlobDat = R_AARCH64_GLOB_DAT, kAbs64 = R_AARCH64_ABS64;
#else
#error "unsupported architecture"
#endif

struct Context
{
    std::span<const GotHook> hooks;
    uintptr_t self;
    int patched = 0;
    void** last_slot = nullptr;
    void* last_value = nullptr;
    GotScan* scan = nullptr;
    std::vector<GotScan::Module> modules {}; // the new ones and what was known of the others
    bool unfinished = false;
};

// Another thread may be in dlopen: modules are in the list before they are relocated. With lazy binding the dynamic linker then adds the
// base to whatever a slot holds, which makes garbage of an address of ours. The slots are relocated last and in order, and until then
// they have small addresses from when the module was linked
bool relocated(const dl_phdr_info* info, const ElfW(Sym)* symtab, const ElfW(Rela)* slots, size_t count, const ElfW(Rela)* others, size_t other_count)
{
    if (info->dlpi_addr == 0)
        return true;
    uintptr_t size = 0;
    for (int i = 0; i < info->dlpi_phnum; i++)
        if (const auto& ph = info->dlpi_phdr[i]; ph.p_type == PT_LOAD && ph.p_vaddr + ph.p_memsz > size)
            size = ph.p_vaddr + ph.p_memsz;
    while (count > 0)
        if (const auto& rela = slots[--count]; ELF64_R_TYPE(rela.r_info) == kJumpSlot)
            return __atomic_load_n(reinterpret_cast<uintptr_t*>(info->dlpi_addr + rela.r_offset), __ATOMIC_ACQUIRE) >= size;
    while (other_count > 0) // built without a PLT. These hold 0 until then
        if (const auto& rela = others[--other_count];
            ELF64_R_TYPE(rela.r_info) == kGlobDat && ELF64_ST_BIND(symtab[ELF64_R_SYM(rela.r_info)].st_info) == STB_GLOBAL)
            return __atomic_load_n(reinterpret_cast<uintptr_t*>(info->dlpi_addr + rela.r_offset), __ATOMIC_ACQUIRE) != 0;
    return true;
}

// Whether the module was already there at the last search, which is then still good
bool known_module(Context& ctx, const void* dynamic, const char* name)
{
    const size_t hash = std::hash<std::string_view> {}(name);
    const auto& old = ctx.scan->modules;
    const size_t start = ctx.modules.size(); // where it was, unless something before it was unloaded
    for (size_t i = 0; i < old.size(); i++)
    {
        const auto& m = old[(start + i) % old.size()];
        if (m.dynamic != dynamic)
            continue;
        if (m.name != hash || (m.slot && __atomic_load_n(m.slot, __ATOMIC_ACQUIRE) != m.value))
            break;
        ctx.modules.push_back(m);
        ctx.patched += m.slots;
        return true;
    }
    ctx.modules.push_back({ dynamic, hash, nullptr, nullptr, 0 });
    return false;
}

bool contains(const dl_phdr_info* info, uintptr_t address)
{
    for (int i = 0; i < info->dlpi_phnum; i++)
    {
        const auto& ph = info->dlpi_phdr[i];
        if (ph.p_type == PT_LOAD && address - (info->dlpi_addr + ph.p_vaddr) < ph.p_memsz)
            return true;
    }
    return false;
}

bool write_slot(const dl_phdr_info* info, void** slot, void* value)
{
    const auto address = reinterpret_cast<uintptr_t>(slot);
    const auto page_size = uintptr_t(sysconf(_SC_PAGESIZE));
    void* page = reinterpret_cast<void*>(address & ~(page_size - 1));

    bool relro = false;
    for (int i = 0; i < info->dlpi_phnum; i++)
    {
        const auto& ph = info->dlpi_phdr[i];
        if (ph.p_type == PT_GNU_RELRO && address - (info->dlpi_addr + ph.p_vaddr) < ph.p_memsz)
            relro = true;
    }

    if (relro && mprotect(page, page_size, PROT_READ | PROT_WRITE) != 0)
        return false;
    __atomic_store_n(slot, value, __ATOMIC_RELEASE);
    if (relro)
        mprotect(page, page_size, PROT_READ);
    return true;
}

int visit_module(dl_phdr_info* info, size_t, void* user)
{
    auto& ctx = *static_cast<Context*>(user);
    if (ctx.scan)
    {
        ctx.scan->adds = info->dlpi_adds;
        ctx.scan->subs = info->dlpi_subs;
        for (const auto address : ctx.scan->excluded)
            if (contains(info, address))
                return 0;
    }
    if (contains(info, ctx.self))
        return 0;

    const ElfW(Dyn)* dynamic = nullptr;
    for (int i = 0; i < info->dlpi_phnum; i++)
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC)
            dynamic = reinterpret_cast<const ElfW(Dyn)*>(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
    if (!dynamic)
        return 0;
    if (ctx.scan && known_module(ctx, dynamic, info->dlpi_name))
        return 0;
    const int before = ctx.patched;

    // glibc relocates these pointers in place, except in read-only dynamic sections such as the vDSO's.
    const auto pointer = [&](ElfW(Addr) p) { return p < info->dlpi_addr ? p + info->dlpi_addr : p; };

    const ElfW(Sym)* symtab = nullptr;
    const char* strtab = nullptr;
    struct { const ElfW(Rela)* data = nullptr; size_t bytes = 0; } tables[2];
    for (auto* d = dynamic; d->d_tag != DT_NULL; d++)
    {
        switch (d->d_tag)
        {
        case DT_SYMTAB: symtab = reinterpret_cast<const ElfW(Sym)*>(pointer(d->d_un.d_ptr)); break;
        case DT_STRTAB: strtab = reinterpret_cast<const char*>(pointer(d->d_un.d_ptr)); break;
        case DT_JMPREL: tables[0].data = reinterpret_cast<const ElfW(Rela)*>(pointer(d->d_un.d_ptr)); break;
        case DT_PLTRELSZ: tables[0].bytes = d->d_un.d_val; break;
        case DT_RELA: tables[1].data = reinterpret_cast<const ElfW(Rela)*>(pointer(d->d_un.d_ptr)); break;
        case DT_RELASZ: tables[1].bytes = d->d_un.d_val; break;
        }
    }
    if (!symtab || !strtab)
        return 0;
    if (!relocated(info, symtab, tables[0].data, tables[0].bytes / sizeof(ElfW(Rela)), tables[1].data, tables[1].bytes / sizeof(ElfW(Rela))))
    {
        ctx.unfinished = true;
        if (ctx.scan)
            ctx.modules.pop_back(); // new again the next time
        return 0;
    }

    for (const auto& table : tables)
    {
        if (!table.data)
            continue;
        for (size_t i = 0; i < table.bytes / sizeof(ElfW(Rela)); i++)
        {
            const auto& rela = table.data[i];
            const auto type = uint32_t(ELF64_R_TYPE(rela.r_info));
            if (type != kJumpSlot && type != kGlobDat && !(type == kAbs64 && rela.r_addend == 0))
                continue;
            const auto& sym = symtab[ELF64_R_SYM(rela.r_info)];
            if (sym.st_shndx != SHN_UNDEF || sym.st_name == 0)
                continue;

            const char* name = strtab + sym.st_name;
            for (const auto& hook : ctx.hooks)
            {
                if (!*hook.original || std::strcmp(name, hook.symbol) != 0)
                    continue;
                auto** slot = reinterpret_cast<void**>(info->dlpi_addr + rela.r_offset);
                if (__atomic_load_n(slot, __ATOMIC_ACQUIRE) == hook.replacement ||
                    write_slot(info, slot, hook.replacement))
                {
                    ctx.patched++;
                    ctx.last_slot = slot;
                    ctx.last_value = hook.replacement;
                }
                else
                    LOG_ERROR("got: cannot write the slot of %s", name);
                LOG_DEBUG("got: %s in %s", name, *info->dlpi_name ? info->dlpi_name : "main executable");
            }
        }
    }
    if (ctx.scan && ctx.patched > before)
    {
        auto& m = ctx.modules.back();
        m.slot = ctx.last_slot;
        m.value = ctx.last_value;
        m.slots = ctx.patched - before;
    }
    return 0;
}

void find_originals(std::span<const GotHook> hooks)
{
    // With lazy binding the slot may still hold a PLT stub, so the original comes from the global scope instead.
    // That is also where the dynamic linker would look, so preloaded interposers stay in the call chain.
    for (const auto& hook : hooks)
        if (!*hook.original)
            *hook.original = dlsym(RTLD_DEFAULT, hook.symbol);
}
} // namespace

int install_got_hooks(std::span<const GotHook> hooks)
{
    find_originals(hooks);
    Context ctx { hooks, reinterpret_cast<uintptr_t>(&visit_module) };
    dl_iterate_phdr(visit_module, &ctx);
    return ctx.patched;
}

bool modules_changed(const GotScan& scan)
{
    if (scan.unfinished > 0 && scan.unfinished < 10000) // not forever, in case one only looks that way
        return true;
    // Stops at the first module, all of them come with the same counters
    return dl_iterate_phdr([](dl_phdr_info* info, size_t, void* user) {
        const auto& last = *static_cast<const GotScan*>(user);
        return info->dlpi_adds != last.adds || info->dlpi_subs != last.subs ? 1 : 2;
    }, const_cast<GotScan*>(&scan)) == 1;
}

void install_got_hooks(std::span<const GotHook> hooks, GotScan& scan)
{
    find_originals(hooks);
    Context ctx { hooks, reinterpret_cast<uintptr_t>(&visit_module) };
    ctx.scan = &scan;
    dl_iterate_phdr(visit_module, &ctx);
    scan.modules = std::move(ctx.modules);
    scan.slots = ctx.patched;
    scan.unfinished = ctx.unfinished ? scan.unfinished + 1 : 0;
}

int replace_saved_pointers(std::span<const SavedPointer> pointers, std::span<const uintptr_t> excluded)
{
    struct Search
    {
        std::span<const SavedPointer> pointers;
        std::span<const uintptr_t> excluded;
        int found = 0;
    } search { pointers, excluded };

    dl_iterate_phdr([](dl_phdr_info* info, size_t, void* user) {
        auto& s = *static_cast<Search*>(user);
        const std::string_view path = info->dlpi_name;
        const auto name = path.substr(path.rfind('/') + 1);
        if (name.starts_with("ld-linux") || name.starts_with("libc.so") ||
            contains(info, reinterpret_cast<uintptr_t>(&visit_module)))
            return 0;
        for (const auto address : s.excluded)
            if (contains(info, address))
                return 0;

        uintptr_t relro = 0, relro_end = 0; // the slots in there are install_got_hooks' business
        for (int i = 0; i < info->dlpi_phnum; i++)
            if (const auto& ph = info->dlpi_phdr[i]; ph.p_type == PT_GNU_RELRO)
                relro = info->dlpi_addr + ph.p_vaddr, relro_end = relro + ph.p_memsz;
        for (int i = 0; i < info->dlpi_phnum; i++)
        {
            const auto& ph = info->dlpi_phdr[i];
            if (ph.p_type != PT_LOAD || !(ph.p_flags & PF_W))
                continue;
            const uintptr_t end = info->dlpi_addr + ph.p_vaddr + ph.p_memsz;
            for (uintptr_t p = (info->dlpi_addr + ph.p_vaddr + 7) & ~uintptr_t(7); p + 8 <= end; p += 8)
            {
                if (p >= relro && p < relro_end)
                    continue;
                auto* word = reinterpret_cast<const void**>(p);
                const void* value = __atomic_load_n(word, __ATOMIC_RELAXED);
                if (!value)
                    continue;
                for (const auto& pointer : s.pointers)
                    if (value == pointer.original)
                    {
                        __atomic_store_n(word, static_cast<const void*>(pointer.replacement), __ATOMIC_RELEASE);
                        s.found++;
                        LOG_DEBUG("got: saved pointer to %s in %s", pointer.symbol, *info->dlpi_name ? info->dlpi_name : "main executable");
                        break;
                    }
            }
        }
        return 0;
    }, &search);
    return search.found;
}
} // namespace ns
