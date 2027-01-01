#include "layer/device_features.hpp"
#include "core/log.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <dlfcn.h>
#include <map>
#include <mutex>
#include <strings.h>
#include <utility>

namespace ns
{
namespace feature_users
{
const FeatureUser fsr31 { "FSR 3.1 (built in)", parse_vulkan_requirements(R"(
; Two features about storage images that every desktop GPU has
[Base]
ApiVersion=1.1
Features=VkPhysicalDeviceFeatures::shaderStorageImageExtendedFormats
Features=VkPhysicalDeviceFeatures::shaderStorageImageWriteWithoutFormat

; For its faster shaders, see third_party/fidelityfx-fsr3/generate_shaders.py
[16 bit types]
ApiVersion=1.2
Features=VkPhysicalDeviceFeatures::shaderInt16, VkPhysicalDeviceShaderFloat16Int8Features::shaderFloat16
)") };

const FeatureUser fsr4 { "FSR 4 (built in)", parse_vulkan_requirements(R"(
[Base]
ApiVersion=1.3
DeviceExtensions=VK_EXT_descriptor_buffer
Features=VkPhysicalDeviceDescriptorBufferFeaturesEXT::descriptorBuffer
Features=VkPhysicalDeviceBufferDeviceAddressFeatures::bufferDeviceAddress
Features=VkPhysicalDeviceSynchronization2Features::synchronization2
Features=VkPhysicalDeviceSubgroupSizeControlFeatures::subgroupSizeControl
Features=VkPhysicalDeviceSubgroupSizeControlFeatures::computeFullSubgroups

; It uses these when they are there
[Storage images]
Features=VkPhysicalDeviceFeatures::shaderStorageImageExtendedFormats
Features=VkPhysicalDeviceFeatures::shaderStorageImageWriteWithoutFormat
[Reading storage images]
Features=VkPhysicalDeviceFeatures::shaderStorageImageReadWithoutFormat
[16 bit integers]
Features=VkPhysicalDeviceFeatures::shaderInt16
[64 bit integers]
Features=VkPhysicalDeviceFeatures::shaderInt64
[16 bit storage]
Features=VkPhysicalDevice16BitStorageFeatures::storageBuffer16BitAccess
[8 bit storage]
Features=VkPhysicalDevice8BitStorageFeatures::storageBuffer8BitAccess
[16 bit floats]
Features=VkPhysicalDeviceShaderFloat16Int8Features::shaderFloat16
[8 bit integers]
Features=VkPhysicalDeviceShaderFloat16Int8Features::shaderInt8
[Memory model]
Features=VkPhysicalDeviceVulkanMemoryModelFeatures::vulkanMemoryModel
[Memory model of the device]
Features=VkPhysicalDeviceVulkanMemoryModelFeatures::vulkanMemoryModel
Features=VkPhysicalDeviceVulkanMemoryModelFeatures::vulkanMemoryModelDeviceScope
[Descriptor arrays]
Features=VkPhysicalDeviceDescriptorIndexingFeatures::runtimeDescriptorArray
[Scalar block layout]
Features=VkPhysicalDeviceScalarBlockLayoutFeatures::scalarBlockLayout
[Dot product]
Features=VkPhysicalDeviceShaderIntegerDotProductFeatures::shaderIntegerDotProduct
[Maintenance 4]
Features=VkPhysicalDeviceMaintenance4Features::maintenance4

; FP8 only, the INT8 model runs without
[Cooperative matrix]
DeviceExtensions=VK_KHR_cooperative_matrix
Features=VkPhysicalDeviceCooperativeMatrixFeaturesKHR::cooperativeMatrix
[FP8 model]
DeviceExtensions=VK_KHR_cooperative_matrix, VK_EXT_shader_float8
Features=VkPhysicalDeviceCooperativeMatrixFeaturesKHR::cooperativeMatrix
Features=VkPhysicalDeviceShaderFloat8FeaturesEXT::shaderFloat8
Features=VkPhysicalDeviceShaderFloat8FeaturesEXT::shaderFloat8CooperativeMatrix
; Its shaders declare it. RADV runs them without it, which only the validation layer minds
[Matrix conversions]
DeviceExtensions=VK_KHR_cooperative_matrix, VK_NV_cooperative_matrix2
Features=VkPhysicalDeviceCooperativeMatrixFeaturesKHR::cooperativeMatrix
Features=VkPhysicalDeviceCooperativeMatrix2FeaturesNV::cooperativeMatrixConversions
)") };

// Without it frames are held by waiting
const FeatureUser framegen { "Frame generation (built in)", parse_vulkan_requirements(R"(
[Present timing]
InstanceExtensions=VK_KHR_get_surface_capabilities2
DeviceExtensions=VK_EXT_present_timing, VK_KHR_present_id2, VK_KHR_calibrated_timestamps
Features=VkPhysicalDevicePresentTimingFeaturesEXT::presentTiming
Features=VkPhysicalDevicePresentTimingFeaturesEXT::presentAtAbsoluteTime
Features=VkPhysicalDevicePresentId2FeaturesKHR::presentId2

; Besides what the upscaler needs
[FSR FG]
Features=VkPhysicalDeviceFeatures::shaderStorageImageReadWithoutFormat
)") };

const FeatureUser textures { "Textures (built in)", parse_vulkan_requirements(R"(
[Anisotropic filtering]
Features=VkPhysicalDeviceFeatures::samplerAnisotropy
)") };
} // namespace feature_users

namespace
{
// Features that are only in a combined struct, and the extension that is the same as enabling them. When both are there, the
// feature has to be on
struct PromotedExtension
{
    const char *extension, *feature;
};
constexpr PromotedExtension kPromoted[] = {
    { VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME, "VkPhysicalDeviceVulkan12Features::samplerMirrorClampToEdge" },
    { VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME, "VkPhysicalDeviceVulkan12Features::drawIndirectCount" },
    { VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME, "VkPhysicalDeviceVulkan12Features::descriptorIndexing" },
    { VK_EXT_SAMPLER_FILTER_MINMAX_EXTENSION_NAME, "VkPhysicalDeviceVulkan12Features::samplerFilterMinmax" },
    { VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME, "VkPhysicalDeviceVulkan12Features::shaderOutputViewportIndex" },
    { VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME, "VkPhysicalDeviceVulkan12Features::shaderOutputLayer" },
    { VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, "VkPhysicalDeviceVulkan14Features::pushDescriptor" },
};

const VulkanFeature& known_feature(const char* name)
{
    static std::map<std::string, VulkanFeature> features;
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    if (const auto it = features.find(name); it != features.end())
        return it->second;
    return features.emplace(name, find_vulkan_feature(name).value()).first->second;
}

template <typename T = VkBaseInStructure> T* find_struct(const void* next, int32_t type)
{
    for (auto* s = static_cast<const VkBaseInStructure*>(next); s; s = s->pNext)
        if (int32_t(s->sType) == type)
            return const_cast<T*>(reinterpret_cast<const T*>(s));
    return nullptr;
}

VkBool32& member(void* structure, uint32_t index)
{
    return *reinterpret_cast<VkBool32*>(static_cast<std::byte*>(structure) + VulkanFeatureStruct::offset(index));
}

// A feature struct with everything off
class OwnStruct
{
  public:
    explicit OwnStruct(const VulkanFeatureStruct& structure)
        : m_data(new std::max_align_t[(structure.size() + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t)] {})
    {
        get()->sType = VkStructureType(structure.type);
    }
    VkBaseOutStructure* get() const { return reinterpret_cast<VkBaseOutStructure*>(m_data.get()); }

  private:
    std::unique_ptr<std::max_align_t[]> m_data;
};

bool contains(const std::vector<std::string>& list, std::string_view name) { return std::ranges::find(list, name) != list.end(); }
bool contains(const std::vector<VkExtensionProperties>& list, std::string_view name)
{
    return std::ranges::any_of(list, [&](const auto& extension) { return name == extension.extensionName; });
}
void add(std::vector<std::string>& list, const std::string& name)
{
    if (!contains(list, name))
        list.push_back(name);
}
} // namespace

struct DeviceFeatures::Impl
{
    const InstanceData& instance;
    VkPhysicalDevice gpu;
    VkDeviceCreateInfo info;
    uint32_t api_version = VK_API_VERSION_1_0;
    std::vector<VkExtensionProperties> available;
    std::vector<std::string> extensions; // the game's, and what is added
    std::vector<const char*> extension_names;
    std::vector<VulkanFeature> added;
    std::vector<FeatureSet> sets;

    std::map<int32_t, OwnStruct> supported; // by sType
    std::vector<OwnStruct> own;
    VkPhysicalDeviceFeatures core {};
    std::vector<std::pair<VkBool32*, VkBool32>> undo;

    Impl(const InstanceData& i, VkPhysicalDevice g, const VkDeviceCreateInfo& game) : instance(i), gpu(g), info(game)
    {
        extensions.assign(game.ppEnabledExtensionNames, game.ppEnabledExtensionNames + game.enabledExtensionCount);
        uint32_t count = 0;
        instance.EnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr);
        available.resize(count);
        instance.EnumerateDeviceExtensionProperties(gpu, nullptr, &count, available.data());
        available.resize(count);
        VkPhysicalDeviceProperties props;
        instance.GetPhysicalDeviceProperties(gpu, &props);
        api_version = std::min(instance.api_version, props.apiVersion);
    }

    // CHECKING -----------------------------
    bool is_supported(const VulkanFeatureStruct& structure, uint32_t index)
    {
        if (!instance.GetPhysicalDeviceFeatures2)
            return false;
        auto it = supported.find(structure.type);
        if (it == supported.end())
        {
            it = supported.emplace(structure.type, OwnStruct(structure)).first;
            VkPhysicalDeviceFeatures2 query { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, it->second.get() };
            const bool is_core = structure.type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            instance.GetPhysicalDeviceFeatures2(gpu, is_core ? reinterpret_cast<VkPhysicalDeviceFeatures2*>(it->second.get()) : &query);
        }
        return member(it->second.get(), index);
    }

    // As the device will be created with, by the game or by us
    bool is_enabled(const VulkanFeature& feature) const
    {
        if (std::ranges::find(added, feature) != added.end())
            return true;
        if (feature.structure->type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2)
        {
            if (auto* features = find_struct(info.pNext, feature.structure->type))
                return member(features, feature.index);
            VkPhysicalDeviceFeatures2 features { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
            if (info.pEnabledFeatures)
                features.features = *info.pEnabledFeatures;
            return member(&features, feature.index);
        }
        if (auto* combined = feature.combined ? find_struct(info.pNext, feature.combined->type) : nullptr)
            return member(combined, feature.combined_index);
        auto* own_struct = find_struct(info.pNext, feature.structure->type);
        return own_struct && member(own_struct, feature.index);
    }

    // What rules out what: the validation rules of VkDeviceCreateInfo. The other side may be the game's
    std::string conflict(const std::vector<std::string>& extra, const std::vector<VulkanFeature>& features) const
    {
        const auto extension = [&](const char* name) { return contains(extensions, name) || contains(extra, name); };
        const auto feature = [&](const char* name) {
            const auto& wanted = known_feature(name);
            return std::ranges::find(features, wanted) != features.end() || is_enabled(wanted);
        };
        if (extension(VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) &&
            (extension(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) || feature("VkPhysicalDeviceBufferDeviceAddressFeatures::bufferDeviceAddress")))
            return "a device without VK_EXT_buffer_device_address";
        if (extension(VK_AMD_SHADER_FRAGMENT_MASK_EXTENSION_NAME) && feature("VkPhysicalDeviceDescriptorBufferFeaturesEXT::descriptorBuffer"))
            return "a device without VK_AMD_shader_fragment_mask";
        return {};
    }

    // Enables the set, or returns what is missing
    std::string add_set(const VulkanRequirements& set)
    {
        std::string missing = set.error;
        const auto require = [&](bool ok, const std::string& what) {
            if (!ok)
                missing += (missing.empty() ? "" : ", ") + what;
        };
        require(set.api_version <= api_version, "Vulkan " + std::to_string(VK_API_VERSION_MAJOR(set.api_version)) + "." +
                                                    std::to_string(VK_API_VERSION_MINOR(set.api_version)));
        for (const auto& name : set.instance_extensions)
            require(contains(instance.extensions, name), name);

        std::vector<std::string> new_extensions;
        const auto add_extension = [&](const std::string& name) {
            if (contains(extensions, name))
                return;
            require(contains(available, name), name);
            add(new_extensions, name);
        };
        for (const auto& name : set.device_extensions)
            add_extension(name);

        std::vector<VulkanFeature> new_features;
        for (const auto& feature : set.features)
        {
            const bool only_combined = feature.structure->type != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 && !feature.combined &&
                                       std::string_view(feature.structure->name).starts_with("VkPhysicalDeviceVulkan1");
            if (only_combined && !find_struct(info.pNext, feature.structure->type))
            {
                // The game may have structs this one can't be combined with
                const auto* same = std::ranges::find_if(kPromoted, [&](const auto& p) { return known_feature(p.feature) == feature; });
                if (same != std::end(kPromoted))
                    add_extension(same->extension);
                else
                    require(false, feature.name());
                continue;
            }
            require(is_supported(*feature.structure, feature.index), feature.name());
            new_features.push_back(feature);
        }
        // Extensions the game's struct has a feature for
        for (const auto& [extension, name] : kPromoted)
            if (const auto& feature = known_feature(name); contains(new_extensions, extension) && find_struct(info.pNext, feature.structure->type))
                if (is_supported(*feature.structure, feature.index))
                    new_features.push_back(feature);

        if (const auto what = conflict(new_extensions, new_features); !what.empty())
            require(false, what);
        if (!missing.empty())
            return missing;
        for (const auto& name : new_extensions)
            add(extensions, name);
        for (const auto& feature : new_features)
            if (!is_enabled(feature))
                added.push_back(feature);
        return {};
    }

    void add_user(const FeatureUser& user)
    {
        std::string base_missing;
        const auto is_base = [](const auto& set) { return strcasecmp(set.name.c_str(), kBaseSet) == 0; };
        const auto add_named = [&](const auto& set) {
            sets.push_back({ user.name, set.name, base_missing.empty() ? add_set(set) : "[" + std::string(kBaseSet) + "]" });
            if (is_base(set))
                base_missing = sets.back().missing;
        };
        if (const auto base = std::ranges::find_if(user.sets, is_base); base != user.sets.end())
            add_named(*base);
        for (const auto& set : user.sets)
            if (!is_base(set))
                add_named(set);
    }

    // NGX's list of required extensions has it, so games with DLSS enable it without having a use for it. Without its
    // feature it does nothing, and it can't be combined with the one of Vulkan 1.2 that FSR 4 needs.
    void drop_idle_address_extension()
    {
        const auto* features = find_struct<VkPhysicalDeviceBufferDeviceAddressFeaturesEXT>(
            info.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT);
        if (!features || !features->bufferDeviceAddress)
            std::erase(extensions, VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
    }

    // CHANGING THE GAME'S CHAIN -----------------------------
    void enable(VkBool32& value)
    {
        if (value)
            return;
        undo.emplace_back(&value, value);
        value = VK_TRUE;
    }

    // In the game's struct, or in its VkPhysicalDeviceVulkan1xFeatures, which must not be combined with ours, or in our own
    void enable(const VulkanFeature& feature)
    {
        auto* target = find_struct(info.pNext, feature.structure->type);
        if (feature.structure->type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 && !target)
        {
            if (info.pEnabledFeatures != &core)
            {
                if (info.pEnabledFeatures)
                    core = *info.pEnabledFeatures;
                info.pEnabledFeatures = &core;
            }
            reinterpret_cast<VkBool32*>(&core)[feature.index] = VK_TRUE; // ours, nothing to put back
            return;
        }
        if (auto* combined = feature.combined ? find_struct(info.pNext, feature.combined->type) : nullptr)
            return enable(member(combined, feature.combined_index));
        if (!target)
        {
            auto* added_struct = own.emplace_back(*feature.structure).get();
            added_struct->pNext = static_cast<VkBaseOutStructure*>(const_cast<void*>(info.pNext));
            info.pNext = target = reinterpret_cast<VkBaseInStructure*>(added_struct);
        }
        enable(member(target, feature.index));
    }

    void finish()
    {
        for (const auto& feature : added)
            enable(feature);
        for (const auto& name : extensions)
            extension_names.push_back(name.c_str());
        info.enabledExtensionCount = uint32_t(extension_names.size());
        info.ppEnabledExtensionNames = extension_names.data();
    }
};

DeviceFeatures::DeviceFeatures(const InstanceData& instance, VkPhysicalDevice gpu, const VkDeviceCreateInfo& game,
                               const std::vector<FeatureUser>& users)
    : m_impl(std::make_unique<Impl>(instance, gpu, game))
{
    const auto needs_address = [](const VulkanRequirements& set) {
        return std::ranges::find(set.features, known_feature("VkPhysicalDeviceBufferDeviceAddressFeatures::bufferDeviceAddress")) != set.features.end() ||
               contains(set.device_extensions, VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
    };
    if (std::ranges::any_of(users, [&](const auto& user) { return std::ranges::any_of(user.sets, needs_address); }))
        m_impl->drop_idle_address_extension();
    for (const auto& user : users)
        m_impl->add_user(user);

    const auto enabled = [&](const char* name) { return m_impl->is_enabled(known_feature(name)); };
    m_fsr31 = m_impl->api_version >= VK_API_VERSION_1_1 && enabled("VkPhysicalDeviceFeatures::shaderStorageImageExtendedFormats") &&
              enabled("VkPhysicalDeviceFeatures::shaderStorageImageWriteWithoutFormat");
    m_fsr31_fp16 = m_fsr31 && enabled("VkPhysicalDeviceFeatures::shaderInt16") &&
                   enabled("VkPhysicalDeviceShaderFloat16Int8Features::shaderFloat16");
    const auto* address_ext = find_struct<VkPhysicalDeviceBufferDeviceAddressFeaturesEXT>(
        m_impl->info.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT);
    m_memory_device_address = enabled("VkPhysicalDeviceBufferDeviceAddressFeatures::bufferDeviceAddress");
    m_buffer_device_address = m_memory_device_address || (address_ext && address_ext->bufferDeviceAddress);
    m_impl->finish();
}

DeviceFeatures::~DeviceFeatures()
{
    for (auto it = m_impl->undo.rbegin(); it != m_impl->undo.rend(); ++it)
        *it->first = it->second;
}

const VkDeviceCreateInfo& DeviceFeatures::info() const { return m_impl->info; }
const std::vector<FeatureSet>& DeviceFeatures::sets() const { return m_impl->sets; }

const FeatureSet* DeviceData::find_set(std::string_view user, std::string_view set) const
{
    const auto same = [](const std::string& a, std::string_view b) { return a.size() == b.size() && strncasecmp(a.data(), b.data(), b.size()) == 0; };
    const auto it = std::ranges::find_if(feature_sets, [&](const auto& s) { return same(s.user, user) && same(s.set, set); });
    return it != feature_sets.end() ? &*it : nullptr;
}

// INSTANCE -----------------------------
uint32_t needed_api_version(const std::vector<FeatureUser>& users)
{
    uint32_t version = VK_API_VERSION_1_0;
    for (const auto& user : users)
        for (const auto& set : user.sets)
            if (set.error.empty())
                version = std::max(version, set.api_version);
    return version;
}

std::vector<std::string> needed_instance_extensions(const std::vector<FeatureUser>& users, const VkInstanceCreateInfo& game)
{
    const std::vector<std::string> enabled(game.ppEnabledExtensionNames, game.ppEnabledExtensionNames + game.enabledExtensionCount);
    std::vector<std::string> needed;
    for (const auto& user : users)
        for (const auto& set : user.sets)
            if (set.error.empty())
                for (const auto& name : set.instance_extensions)
                    if (!contains(enabled, name))
                        add(needed, name);
    if (needed.empty())
        return {};

    // The next layers can't be asked before there is an instance, only the loader, which called us
    std::vector<VkExtensionProperties> available;
    if (void* loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_NOLOAD))
    {
        const auto enumerate = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(dlsym(loader, "vkEnumerateInstanceExtensionProperties"));
        uint32_t count = 0;
        if (enumerate && enumerate(nullptr, &count, nullptr) == VK_SUCCESS)
        {
            available.resize(count);
            if (enumerate(nullptr, &count, available.data()) != VK_SUCCESS)
                count = 0;
            available.resize(count);
        }
        dlclose(loader);
    }
    std::erase_if(needed, [&](const std::string& name) {
        const bool missing = !contains(available, name);
        if (missing)
            LOG_WARN("instance: there is no %s, which an upscaler asks for", name.c_str());
        return missing;
    });
    return needed;
}
} // namespace ns
