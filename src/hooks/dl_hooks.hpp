#pragma once

// Gives a program NativeScaler in place of a library it opens or links, without a renamed file and without LD_PRELOAD:
// dlopen and dlsym are redirected in the modules that import them, like the library's functions in modules that import
// those. See "Following dlopen" in docs/INJECTING.md.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ns::dl
{
struct Function
{
    const char* name;
    void* ours;
};

struct Library
{
    const char* log;                      // what its lines in the log start with
    std::span<const Function> functions;  // exported by libnativescaler.so under these names, that's what dlsym finds
    std::span<const Function> imports;    // for modules that import them
    bool (*matches)(const char* path);    // whether a path means this library, for dlopen and for loaded modules
    bool (*in_global_scope)();            // whether RTLD_DEFAULT and RTLD_NEXT would find it without us
    std::vector<uintptr_t> (*excluded)(); // addresses in modules to leave alone
    // The program uses it. The path is the one it passed to dlopen, otherwise null. Called often
    void (*seen)(const char* how, const char* path);
};

// From then on, for good. The struct has to stay.
void add(const Library& library);

// Looks through the loaded modules. Again whenever there may be new ones, which costs next to nothing when there are
// none. Does nothing without a library.
void install();
int slots();                              // of dlopen and dlsym, 0 means that nothing can be redirected
int import_slots(const Library& library);

// For a library that was loaded before we were there: replaces the functions the program has already looked up and keeps
// in static storage. Returns how many. On the heap they aren't found.
int replace_saved(const Library& library, void* handle);
// The paths of the loaded modules the library matches
std::vector<std::string> loaded(bool (*matches)(const char* path));
std::string_view file_name(const char* path);
} // namespace ns::dl
