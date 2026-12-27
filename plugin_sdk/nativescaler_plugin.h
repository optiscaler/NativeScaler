// SPDX-License-Identifier: MIT
// Copyright (c) 2026 OptiScaler contributors

/*
 * Addition to optiscaler_plugin.h for NativeScaler on Linux: for a library that the game or the Vulkan loader has loaded
 * already, so it doesn't have to be in the plugins folder.
 *
 *   static bool Init(const OptiPluginApi* api, OptiPlugin* plugin) { ... return true; } // the same as OptiPluginInit
 *
 *   // After vkCreateInstance. A Vulkan layer: after its vkCreateInstance has called down the chain
 *   if (!OptiRegisterWithNativeScaler("MyPlugin", Init))
 *       ...; // NativeScaler isn't there, or Init returned false
 *
 * Init is called before the function returns, on the same thread, and only once per process. The settings are in
 * [Plugin.MyPlugin] of OptiScaler.ini. Don't unload the library afterwards.
 */

#ifndef NATIVESCALER_PLUGIN_H
#define NATIVESCALER_PLUGIN_H

#include "optiscaler_plugin.h"

#ifndef _WIN32

#include <dlfcn.h>

// Exported by libnativescaler.so
typedef bool (*PFN_OptiRegisterPlugin)(const char* name, PFN_OptiPluginInit init);

static inline bool OptiRegisterWithNativeScaler(const char* name, PFN_OptiPluginInit init)
{
    void* library = dlopen("libnativescaler.so", RTLD_NOW | RTLD_NOLOAD); // the Vulkan loader has loaded it, or nobody
    if (library == NULL)
        return false;
    PFN_OptiRegisterPlugin registerPlugin;
    *(void**) &registerPlugin = dlsym(library, "OptiRegisterPlugin");
    const bool accepted = registerPlugin != NULL && registerPlugin(name, init);
    dlclose(library); // only the reference from above
    return accepted;
}

#endif
#endif
