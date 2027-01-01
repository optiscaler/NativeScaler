#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace ns
{
// Redirects calls that already loaded modules make to an imported function, by rewriting the importing module's
// relocation slots. No code is patched and nothing is interposed globally.
struct GotHook
{
    const char* symbol;
    void* replacement;
    void** original; // receives what the symbol resolves to in the global scope
};

// Returns the number of slots now pointing at a replacement. Safe to call again after more modules were loaded.
int install_got_hooks(std::span<const GotHook> hooks);

// For hooks that have to follow every module that gets loaded: only what is new since the last call is searched, and
// finding out that nothing is costs next to nothing.
struct GotScan
{
    struct Module
    {
        const void* dynamic; // its dynamic section
        size_t name;         // hash. Another module may be loaded to the address of one that is gone
        void** slot;         // one that was patched: when the same module was unloaded and loaded again, it isn't
        void* value;
        int slots;
    };
    unsigned long long adds = 0, subs = 0; // the dynamic linker's counters
    std::vector<Module> modules;           // of the last search, in the dynamic linker's order
    std::vector<uintptr_t> excluded;       // addresses inside modules to leave alone
    int slots = 0;                         // patched in the modules that are loaded
    int unfinished = 0;                    // searches in a row that found a module another thread was still loading
};
bool modules_changed(const GotScan& scan);
void install_got_hooks(std::span<const GotHook> hooks, GotScan& scan); // not thread-safe for one scan

// A function that was looked up before we were there: whoever has the pointer calls it directly, past every slot.
struct SavedPointer
{
    const char* symbol;
    const void* original; // null entries are skipped
    void* replacement;
};
// Finds such pointers by their value, an address nothing else has, in the static storage of all modules and replaces
// them. On the heap they aren't found. Modules that contain one of the excluded addresses are left alone, as is our own.
// Returns the number replaced now, a second call doesn't find the same ones again.
int replace_saved_pointers(std::span<const SavedPointer> pointers, std::span<const uintptr_t> excluded);
} // namespace ns
