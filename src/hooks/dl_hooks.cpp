#include "hooks/dl_hooks.hpp"
#include "core/log.hpp"
#include "hooks/got_hook.hpp"
#include "menu/input/input.hpp"

#include <array>
#include <atomic>
#include <cstring>
#include <dlfcn.h>
#include <iterator>
#include <link.h>
#include <mutex>

namespace ns::dl
{
namespace
{
struct Entry
{
    const Library* library = nullptr;
    GotScan scan;
    std::vector<void*> originals;
    std::vector<GotHook> hooks;
};
std::array<Entry, 4> g_entries;
std::atomic<size_t> g_count { 0 }; // the hooks read the entries' libraries without a lock

std::atomic<int> g_slots { 0 };
void* g_dlopen = nullptr; // the next in line, that of the Steam overlay for example
void* g_dlsym = nullptr;
void* g_dlvsym = nullptr;

std::mutex g_mutex; // the scans
GotScan g_dl_scan;
bool g_added = false; // a library no module was searched for yet

// REPLACEMENTS -----------------------------
// All end in a jump to the original instead of a call. Its caller is then still the program's module, which decides where
// dlopen searches (RUNPATH, $ORIGIN) and what RTLD_NEXT and RTLD_DEFAULT mean. The price is that nothing can run
// after the original: what it has loaded is only searched at the next call that comes by, and to do anything with a
// new module the program usually calls dlsym.
#if defined(__has_cpp_attribute)
#if __has_cpp_attribute(clang::musttail)
#define NS_TAIL_CALL [[clang::musttail]]
#elif __has_cpp_attribute(gnu::musttail)
#define NS_TAIL_CALL [[gnu::musttail]]
#endif
#endif
#ifdef NS_TAIL_CALL
#define NS_TAIL_CALLER
#else // older GCC does it on its own from -O2, but doesn't promise it
#define NS_TAIL_CALL
#define NS_TAIL_CALLER __attribute__((optimize("O2")))
#endif

void scan_locked();

void follow_modules()
{
    // Never wait here: this may run in a constructor, with the dynamic linker's lock held
    const std::unique_lock lock(g_mutex, std::try_to_lock);
    if (lock && modules_changed(g_dl_scan))
        scan_locked();
}

void* open_ours(const char* path)
{
    if (!path)
        return nullptr;
    // libnativescaler.so is found by the dynamic linker, and a plugin may only want to register itself
    for (size_t i = 0; i < g_count; i++)
    {
        const auto& library = *g_entries[i].library;
        if (!library.matches(path))
            continue;
        static const char* own_path = [] {
            Dl_info self {};
            dladdr(reinterpret_cast<void*>(&install), &self);
            return self.dli_fname;
        }();
        // A reference of its own, so the program can dlclose it
        void* self = dlopen(own_path, RTLD_NOW | RTLD_NOLOAD);
        if (!self)
        {
            LOG_ERROR("%s: can't open %s: %s", library.log, own_path, dlerror());
            return nullptr;
        }
        LOG_INFO("%s: dlopen of %s redirected", library.log, path);
        library.seen("loaded the library", path);
        return self;
    }
    return nullptr;
}

const char* path_of(void* handle)
{
    link_map* map = nullptr;
    return dlinfo(handle, RTLD_DI_LINKMAP, &map) == 0 && map ? map->l_name : nullptr;
}

void* symbol_ours(void* handle, const char* name)
{
    if (!name)
        return nullptr;
    for (size_t i = 0; i < g_count; i++)
    {
        const auto& library = *g_entries[i].library;
        for (const auto& function : library.functions)
        {
            if (std::strcmp(name, function.name) != 0)
                continue;
            if (handle == RTLD_DEFAULT || handle == RTLD_NEXT)
            {
                if (!library.in_global_scope())
                    return nullptr;
            }
            else
            {
                // A handle from before we were there. Anything that isn't one of these libraries stays as it is
                void* real = dlsym(handle, name);
                Dl_info info {};
                if (real == function.ours) // the program asked for libnativescaler.so
                {
                    library.seen("looked the functions up in libnativescaler.so", nullptr);
                    return real;
                }
                if (real ? !dladdr(real, &info) || !library.matches(info.dli_fname) : !library.matches(path_of(handle)))
                    return nullptr;
                if (!real)
                    dlerror(); // an older version that lacks the function. We have it, so there is no error
            }
            LOG_INFO("%s: dlsym of %s redirected", library.log, name);
            library.seen("looked the functions up", nullptr);
            return function.ours;
        }
    }
    return nullptr;
}

NS_TAIL_CALLER void* hooked_dlopen(const char* path, int mode)
{
    follow_modules();
    if (void* self = open_ours(path))
        return self;
    NS_TAIL_CALL return reinterpret_cast<void* (*)(const char*, int)>(g_dlopen)(path, mode);
}

NS_TAIL_CALLER void* hooked_dlsym(void* handle, const char* name)
{
    follow_modules();
    if (void* ours = symbol_ours(handle, name))
        return ours;
    if (void* ours = input::sdl_symbol(handle, name, __builtin_return_address(0)))
        return ours;
    NS_TAIL_CALL return reinterpret_cast<void* (*)(void*, const char*)>(g_dlsym)(handle, name);
}

NS_TAIL_CALLER void* hooked_dlvsym(void* handle, const char* name, const char* version)
{
    follow_modules();
    if (void* ours = symbol_ours(handle, name))
        return ours;
    NS_TAIL_CALL return reinterpret_cast<void* (*)(void*, const char*, const char*)>(g_dlvsym)(handle, name, version);
}

// SCANS -----------------------------
void scan_locked()
{
    static GotHook dl_hooks[] = {
        { "dlopen", reinterpret_cast<void*>(&hooked_dlopen), &g_dlopen },
        { "dlsym", reinterpret_cast<void*>(&hooked_dlsym), &g_dlsym },
        { "dlvsym", reinterpret_cast<void*>(&hooked_dlvsym), &g_dlvsym },
    };
    for (const auto& hook : dl_hooks)
        if (!*hook.original)
            *hook.original = dlsym(RTLD_DEFAULT, hook.symbol);

    // Not in an interposer's own library, its call to the next one would come back to it. Not in the libraries we stand in
    // for, or a loader among them would get us in place of what it loads. And that includes our own provider.
    std::vector<uintptr_t> excluded = { reinterpret_cast<uintptr_t>(g_dlopen), reinterpret_cast<uintptr_t>(g_dlsym) };
    const size_t count = g_count;
    for (size_t i = 0; i < count; i++)
    {
        const auto more = g_entries[i].library->excluded();
        excluded.insert(excluded.end(), more.begin(), more.end());
    }
    g_dl_scan.excluded = excluded;
    install_got_hooks(dl_hooks, g_dl_scan);
    g_slots = g_dl_scan.slots;
    for (size_t i = 0; i < count; i++)
    {
        auto& entry = g_entries[i];
        entry.scan.excluded = excluded;
        install_got_hooks(entry.hooks, entry.scan);
        LOG_DEBUG("%s: %d dlopen and dlsym slots, %d import slots", entry.library->log, g_dl_scan.slots, entry.scan.slots);
        if (entry.scan.slots > 0)
            entry.library->seen("imports the functions", nullptr);
    }
    g_added = false;
}
} // namespace

void add(const Library& library)
{
    std::lock_guard lock(g_mutex);
    const size_t index = g_count;
    if (index == g_entries.size())
        return;
    auto& entry = g_entries[index];
    entry.library = &library;
    // The original only has to be there: a library of the program that was opened with RTLD_LOCAL has its functions
    // outside the scope install_got_hooks looks in
    for (const auto& function : library.imports)
        entry.originals.push_back(function.ours);
    for (size_t i = 0; i < library.imports.size(); i++)
        entry.hooks.push_back({ library.imports[i].name, library.imports[i].ours, &entry.originals[i] });
    g_added = true;
    g_count = index + 1;
}

void install()
{
    if (!g_count)
        return;
    std::lock_guard lock(g_mutex);
    if (g_added || modules_changed(g_dl_scan))
        scan_locked();
}

int slots() { return g_slots; }

int import_slots(const Library& library)
{
    std::lock_guard lock(g_mutex);
    for (size_t i = 0; i < g_count; i++)
        if (g_entries[i].library == &library)
            return g_entries[i].scan.slots;
    return 0;
}

int replace_saved(const Library& library, void* handle)
{
    std::vector<SavedPointer> pointers;
    uintptr_t excluded = 0; // the library itself
    for (const auto& function : library.functions)
    {
        const void* original = dlsym(handle, function.name);
        if (original == function.ours) // someone's link with that name to us
            return 0;
        if (original)
            excluded = reinterpret_cast<uintptr_t>(original);
        pointers.push_back({ function.name, original, function.ours });
    }
    return replace_saved_pointers(pointers, std::span(&excluded, 1));
}

std::vector<std::string> loaded(bool (*matches)(const char* path))
{
    struct Search
    {
        bool (*matches)(const char* path);
        std::vector<std::string> paths;
    } search { matches, {} };
    dl_iterate_phdr([](dl_phdr_info* info, size_t, void* user) {
        auto& s = *static_cast<Search*>(user);
        if (s.matches(info->dlpi_name))
            s.paths.push_back(info->dlpi_name);
        return 0;
    }, &search);
    return search.paths;
}

std::string_view file_name(const char* path)
{
    const std::string_view view = path ? path : "";
    return view.substr(view.rfind('/') + 1);
}
} // namespace ns::dl
