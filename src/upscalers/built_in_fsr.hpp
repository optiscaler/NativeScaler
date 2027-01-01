#pragma once

// FSR 3.1, its frame generation and FSR 2, which are linked into the layer: AMD's source in third_party/fidelityfx-fsr3
namespace ns::ffx
{
void* built_in_function(const char* name); // of the FidelityFX API, as dlsym would find it in a library
}
