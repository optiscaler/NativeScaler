// A module of the fake game that is loaded late and then opens libraries itself, like an engine's renderer. Its RUNPATH has
// a folder nobody else searches, so it notices when dlopen no longer knows who called.

#include <dlfcn.h>

#define API extern "C" __attribute__((visibility("default")))

API void* module_dlopen(const char* name, int mode) { return dlopen(name, mode); }
API void* module_dlsym(void* handle, const char* name) { return dlsym(handle, name); }
API bool module_finds_its_library()
{
    void* handle = dlopen("libns_private.so", RTLD_NOW);
    const bool ok = handle && dlsym(handle, "private_function");
    if (handle)
        dlclose(handle);
    return ok;
}
