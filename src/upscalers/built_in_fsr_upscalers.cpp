// The part of AMD's FidelityFX API that the SDK's source comes without: which upscalers there are. For FSR 3.1 and FSR 2 in
// third_party/fidelityfx-fsr3, and FSR 3.1's frame generation, compiled with those.

#include <api/include/vk/ffx_api_vk.h>
#include <api/internal/ffx_provider.h>
#include <framegeneration/fsr3/include/ffx_provider_fsr3framegeneration.h>
#include <upscalers/fsr3/include/ffx_provider_fsr2.h>
#include <upscalers/fsr3/include/ffx_provider_fsr3upscale.h>

#include <array>

// As ffx_provider_api.hpp has it for the layer
static_assert(FFX_API_CREATE_CONTEXT_DESC_TYPE_ENABLED_FEATURES_VK == 0x010000F0);

namespace
{
// The first one runs when a program doesn't ask for a version
std::array<ffxProvider*, 3> providers()
{
    return { &ffxProvider_FSR3Upscale::GetInstance(), &ffxProvider_FSR2::GetInstance(), &ffxProvider_Fsr3FrameGeneration::GetInstance() };
}
} // namespace

ffxProvider* GetProvider(ffxStructType_t type, uint64_t override_id, void* device, std::optional<ffxProviderExternal>& external)
{
    return GetProvider(type, override_id, device, external, providers());
}

uint64_t GetProviderVersions(ffxStructType_t type, void* device, uint64_t capacity, uint64_t* ids, const char** names,
                             std::optional<ffxProviderExternal>& external)
{
    return GetProviderVersions(type, device, capacity, ids, names, external, providers());
}
