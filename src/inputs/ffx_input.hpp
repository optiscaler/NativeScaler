#pragma once

// The FidelityFX API as an input: programs that load amd_fidelityfx_upscaler_vk.so, or link it, get NativeScaler.
// ffx_input.cpp answers the five functions, ffx_hooks.cpp brings the program's calls to them.

#include "upscalers/ffx_provider.hpp"

namespace ns::ffx_input
{
// At the start of vkCreateInstance, only the first call decides: needs a loaded provider and the config's consent.
void decide();
bool enabled();

// The program uses the API: it loaded or imports the library, or called us. Always false while not enabled.
bool seen();
void set_seen(const char* how);

// Redirects dlopen, dlsym and the ffx* imports of the loaded modules. dl::install() takes care of later ones.
void install_hooks();

// The library the program itself has or wanted, to forward what isn't ours to. Null when there is none.
const ffx::Provider* program_library();
} // namespace ns::ffx_input
