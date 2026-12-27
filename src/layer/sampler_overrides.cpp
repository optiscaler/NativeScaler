#include "layer/sampler_overrides.hpp"
#include "core/config.hpp"
#include "core/log.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <optional>

namespace ns::sampler_overrides
{
namespace
{
struct Settings
{
    std::optional<float> bias;
    bool bias_fixed = false, bias_scale = false, bias_all = false;
    std::optional<int> anisotropy;
    bool compare = true, min_max = true, skip_point = true;
};

std::mutex g_mutex; // for both, the menu is on another thread than the one that loads textures
Settings g_settings;
MipBias g_last;

template <typename T> const T* find_struct(const void* next, VkStructureType type)
{
    for (auto* s = static_cast<const VkBaseInStructure*>(next); s; s = s->pNext)
        if (s->sType == type)
            return reinterpret_cast<const T*>(s);
    return nullptr;
}

// Only mipmapped samplers the game already biased negative, unless MipmapBiasOverrideAll
void apply_mip_bias(const Settings& s, const VkPhysicalDeviceLimits& limits, VkSamplerCreateInfo& info)
{
    if (!(info.minLod != info.maxLod && info.mipLodBias < 0.0f) && !s.bias_all)
        return;

    if (s.bias)
    {
        const float game = info.mipLodBias;
        info.mipLodBias = s.bias_fixed ? *s.bias : s.bias_scale ? game * *s.bias : game + *s.bias;
        info.mipLodBias = std::clamp(info.mipLodBias, -limits.maxSamplerLodBias, std::min(limits.maxSamplerLodBias, 15.99f));
        LOG_DEBUG("samplers: mipmap bias %.3f -> %.3f", game, info.mipLodBias);
    }

    std::lock_guard lock(g_mutex);
    g_last.lowest = std::min(g_last.lowest, info.mipLodBias);
    g_last.highest = std::max(g_last.highest, info.mipLodBias);
}

// Vulkan has no anisotropic filtering for these
bool never_anisotropic(const VkSamplerCreateInfo& info)
{
    constexpr VkSamplerCreateFlags flags = VK_SAMPLER_CREATE_SUBSAMPLED_BIT_EXT | VK_SAMPLER_CREATE_IMAGE_PROCESSING_BIT_QCOM;
    return (info.flags & flags) || info.minFilter > VK_FILTER_LINEAR || info.magFilter > VK_FILTER_LINEAR ||
           find_struct<VkSamplerYcbcrConversionInfo>(info.pNext, VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO);
}

// UpgradeToAF in OptiScaler
bool wants_anisotropy(const Settings& s, const VkSamplerCreateInfo& info)
{
    if (s.skip_point && (info.mipmapMode == VK_SAMPLER_MIPMAP_MODE_NEAREST ||
                         (info.minFilter == VK_FILTER_NEAREST && info.magFilter == VK_FILTER_NEAREST)))
        return false;
    if (info.compareEnable)
        return s.compare;
    const auto* reduction =
        find_struct<VkSamplerReductionModeCreateInfo>(info.pNext, VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO);
    return s.min_max || !reduction || reduction->reductionMode == VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE;
}

void apply_anisotropy(const Settings& s, const DeviceData& device, const VkPhysicalDeviceLimits& limits, VkSamplerCreateInfo& info)
{
    if (!s.anisotropy)
        return;
    if (!device.sampler_anisotropy)
    {
        static std::atomic<bool> logged { false };
        if (!logged.exchange(true))
            LOG_WARN("samplers: no anisotropic filtering, the device was created without it");
        return;
    }

    // One that is anisotropic already only gets another level, whatever its filters are
    if (!info.anisotropyEnable)
    {
        if (never_anisotropic(info) || !wants_anisotropy(s, info))
            return;
        info.minFilter = info.magFilter = VK_FILTER_LINEAR;
        info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        info.anisotropyEnable = VK_TRUE;
        info.maxAnisotropy = 1.0f;
    }
    const float game = info.maxAnisotropy;
    info.maxAnisotropy = std::clamp(float(*s.anisotropy), 1.0f, limits.maxSamplerAnisotropy);
    LOG_DEBUG("samplers: anisotropy %.0f -> %.0f", game, info.maxAnisotropy);
}
} // namespace

void apply_config()
{
    const auto& c = config();
    Settings s;
    if (c.MipmapBiasOverride.has_value())
        s.bias = c.MipmapBiasOverride.value();
    s.bias_fixed = c.MipmapBiasFixedOverride.value_or_default();
    s.bias_scale = c.MipmapBiasScaleOverride.value_or_default();
    s.bias_all = c.MipmapBiasOverrideAll.value_or_default();
    if (c.AnisotropyOverride.has_value())
        s.anisotropy = c.AnisotropyOverride.value();
    s.compare = c.AnisotropyModifyComp.value_or_default();
    s.min_max = c.AnisotropyModifyMinMax.value_or_default();
    s.skip_point = c.AnisotropySkipPointFilter.value_or_default();
    std::lock_guard lock(g_mutex);
    g_settings = s;
}

void apply(const DeviceData& device, VkSamplerCreateInfo& info)
{
    if (info.unnormalizedCoordinates) // has neither mipmaps nor anisotropic filtering
        return;
    Settings s;
    {
        std::lock_guard lock(g_mutex);
        s = g_settings;
    }
    VkPhysicalDeviceProperties props;
    device.instance->GetPhysicalDeviceProperties(device.physical_device, &props);
    apply_mip_bias(s, props.limits, info);
    apply_anisotropy(s, device, props.limits, info);
}

bool has_anisotropy(const VkDeviceCreateInfo& info)
{
    if (const auto* features = find_struct<VkPhysicalDeviceFeatures2>(info.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2))
        return features->features.samplerAnisotropy;
    return info.pEnabledFeatures && info.pEnabledFeatures->samplerAnisotropy;
}

MipBias last_mip_bias()
{
    std::lock_guard lock(g_mutex);
    return g_last;
}

void reset_last_mip_bias()
{
    std::lock_guard lock(g_mutex);
    g_last = {};
}
} // namespace ns::sampler_overrides
