#include "layer/spoofing.hpp"
#include "core/config.hpp"
#include "core/log.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <sys/uio.h>
#include <unistd.h>

namespace ns::spoofing
{
namespace
{
constexpr uint32_t kVendorNvidia = 0x10DE;

// The config as it was when the game started. The menu changes it on another thread than the game asks from
struct Settings
{
    bool gpu = false, extensions = false;
    uint64_t vram = 0; // bytes, 0 for the real size
    uint32_t vendor = 0, device = 0;
    std::optional<uint32_t> target_vendor, target_device;
    std::string name;
} g_settings;

thread_local int t_skip = 0;

// The ones that are listed are OptiScaler's without frame generation. Games may also enable the others because of the vendor
struct Extension
{
    const char* name;
    uint32_t version; // 0: not listed, only taken out when the driver doesn't have it
    VkStructureType features = VK_STRUCTURE_TYPE_MAX_ENUM;
};
constexpr VkStructureType kPresentMeteringFeatures = VkStructureType(1000613001); // older headers have its name in vulkan_beta.h
constexpr Extension kExtensions[] = {
    { VK_NVX_BINARY_IMPORT_EXTENSION_NAME, VK_NVX_BINARY_IMPORT_SPEC_VERSION },
    { VK_NVX_IMAGE_VIEW_HANDLE_EXTENSION_NAME, VK_NVX_IMAGE_VIEW_HANDLE_SPEC_VERSION },
    { VK_NVX_MULTIVIEW_PER_VIEW_ATTRIBUTES_EXTENSION_NAME, VK_NVX_MULTIVIEW_PER_VIEW_ATTRIBUTES_SPEC_VERSION },
    { VK_NV_LOW_LATENCY_EXTENSION_NAME, VK_NV_LOW_LATENCY_SPEC_VERSION },
    { VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME, VK_EXT_BUFFER_DEVICE_ADDRESS_SPEC_VERSION,
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT },
    { VK_NV_OPTICAL_FLOW_EXTENSION_NAME, 0, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPTICAL_FLOW_FEATURES_NV },
    { VK_NV_PRESENT_METERING_EXTENSION_NAME, 0, kPresentMeteringFeatures },
    { VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, 0 },
};

bool contains(const std::vector<VkExtensionProperties>& list, std::string_view name)
{
    return std::any_of(list.begin(), list.end(), [&](const auto& extension) { return name == extension.extensionName; });
}

VkResult real_extensions(const InstanceData& instance, VkPhysicalDevice gpu, std::vector<VkExtensionProperties>& list)
{
    VkResult result;
    do
    {
        uint32_t count = 0;
        result = instance.EnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr);
        if (result != VK_SUCCESS)
            return result;
        list.resize(count);
        result = instance.EnumerateDeviceExtensionProperties(gpu, nullptr, &count, list.data());
        list.resize(count);
    } while (result == VK_INCOMPLETE);
    return result;
}

// PROPERTIES -----------------------------
bool spoof(VkPhysicalDeviceProperties& props)
{
    const auto& s = g_settings;
    if (t_skip || (s.target_vendor && *s.target_vendor != props.vendorID) || (s.target_device && *s.target_device != props.deviceID))
        return false;
    LOG_DEBUG("spoofing: %s is shown as %s", props.deviceName, s.name.c_str());
    std::strncpy(props.deviceName, s.name.c_str(), sizeof(props.deviceName) - 1);
    props.deviceName[sizeof(props.deviceName) - 1] = 0;
    props.vendorID = s.vendor;
    props.deviceID = s.device;
    props.driverVersion = VK_MAKE_API_VERSION(999, 99, 0, 0); // as OptiScaler has it
    return true;
}

template <typename T> void spoof_driver(void* properties)
{
    auto& driver = *static_cast<T*>(properties);
    driver.driverID = VK_DRIVER_ID_NVIDIA_PROPRIETARY;
    std::strcpy(driver.driverName, "NVIDIA");
    std::strcpy(driver.driverInfo, "999.99");
}

void spoof(VkPhysicalDeviceProperties2& props)
{
    if (!spoof(props.properties) || g_settings.vendor != kVendorNvidia)
        return;
    for (auto* next = static_cast<VkBaseOutStructure*>(props.pNext); next; next = next->pNext)
    {
        if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES)
            spoof_driver<VkPhysicalDeviceDriverProperties>(next);
        else if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES) // has the same, OptiScaler leaves it out
            spoof_driver<VkPhysicalDeviceVulkan12Properties>(next);
    }
}

VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceProperties(VkPhysicalDevice gpu, VkPhysicalDeviceProperties* props)
{
    find_instance(gpu)->GetPhysicalDeviceProperties(gpu, props);
    spoof(*props);
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceProperties2(VkPhysicalDevice gpu, VkPhysicalDeviceProperties2* props)
{
    find_instance(gpu)->GetPhysicalDeviceProperties2(gpu, props);
    spoof(*props);
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceProperties2KHR(VkPhysicalDevice gpu, VkPhysicalDeviceProperties2* props)
{
    find_instance(gpu)->GetPhysicalDeviceProperties2KHR(gpu, props);
    spoof(*props);
}

// MEMORY -----------------------------
void spoof(VkPhysicalDeviceMemoryProperties& memory)
{
    if (t_skip)
        return;
    for (uint32_t i = 0; i < memory.memoryHeapCount; i++)
        if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            memory.memoryHeaps[i].size = g_settings.vram;
}

VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceMemoryProperties(VkPhysicalDevice gpu, VkPhysicalDeviceMemoryProperties* memory)
{
    find_instance(gpu)->GetPhysicalDeviceMemoryProperties(gpu, memory);
    spoof(*memory);
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceMemoryProperties2(VkPhysicalDevice gpu, VkPhysicalDeviceMemoryProperties2* memory)
{
    find_instance(gpu)->GetPhysicalDeviceMemoryProperties2(gpu, memory);
    spoof(memory->memoryProperties);
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceMemoryProperties2KHR(VkPhysicalDevice gpu, VkPhysicalDeviceMemoryProperties2* memory)
{
    find_instance(gpu)->GetPhysicalDeviceMemoryProperties2KHR(gpu, memory);
    spoof(memory->memoryProperties);
}

// EXTENSIONS -----------------------------
// The loader checks a new device's extensions with this as well
VKAPI_ATTR VkResult VKAPI_CALL EnumerateDeviceExtensionProperties(VkPhysicalDevice gpu, const char* layer, uint32_t* count,
                                                                  VkExtensionProperties* out)
{
    const auto instance = find_instance(gpu);
    if ((layer && *layer) || t_skip) // a layer's own ones, the loader has them from the manifests
        return instance->EnumerateDeviceExtensionProperties(gpu, layer, count, out);

    std::vector<VkExtensionProperties> list;
    if (const VkResult result = real_extensions(*instance, gpu, list); result != VK_SUCCESS)
        return result;
    for (const auto& extension : kExtensions)
    {
        if (!extension.version || contains(list, extension.name))
            continue;
        VkExtensionProperties entry {};
        std::strncpy(entry.extensionName, extension.name, sizeof(entry.extensionName) - 1);
        entry.specVersion = extension.version;
        list.push_back(entry);
    }
    if (!out)
    {
        *count = uint32_t(list.size());
        return VK_SUCCESS;
    }
    *count = std::min(*count, uint32_t(list.size()));
    std::copy_n(list.begin(), *count, out);
    return *count < list.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

// DEVICE CREATION -----------------------------
// Size of the structs that games have in a VkDeviceCreateInfo, 0 for others
size_t chain_struct_size(VkStructureType type)
{
    switch (int(type)) // not all of them are in older headers
    {
#define X(type, name) case VK_STRUCTURE_TYPE_##type: return sizeof(name);
    X(LOADER_DEVICE_CREATE_INFO, VkLayerDeviceCreateInfo)
    X(DEVICE_GROUP_DEVICE_CREATE_INFO, VkDeviceGroupDeviceCreateInfo)
    X(DEVICE_PRIVATE_DATA_CREATE_INFO, VkDevicePrivateDataCreateInfo)
    X(DEVICE_DIAGNOSTICS_CONFIG_CREATE_INFO_NV, VkDeviceDiagnosticsConfigCreateInfoNV)
    X(DEVICE_MEMORY_OVERALLOCATION_CREATE_INFO_AMD, VkDeviceMemoryOverallocationCreateInfoAMD)
#undef X
#define X(type, name) case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_##type: return sizeof(VkPhysicalDevice##name);
    X(FEATURES_2, Features2)
    X(VULKAN_1_1_FEATURES, Vulkan11Features)
    X(VULKAN_1_2_FEATURES, Vulkan12Features)
    X(VULKAN_1_3_FEATURES, Vulkan13Features)
    X(VULKAN_1_4_FEATURES, Vulkan14Features)
    // Part of a Vulkan version by now
    X(16BIT_STORAGE_FEATURES, 16BitStorageFeatures)
    X(8BIT_STORAGE_FEATURES, 8BitStorageFeatures)
    X(BUFFER_DEVICE_ADDRESS_FEATURES, BufferDeviceAddressFeatures)
    X(DESCRIPTOR_INDEXING_FEATURES, DescriptorIndexingFeatures)
    X(DYNAMIC_RENDERING_FEATURES, DynamicRenderingFeatures)
    X(HOST_IMAGE_COPY_FEATURES, HostImageCopyFeatures)
    X(HOST_QUERY_RESET_FEATURES, HostQueryResetFeatures)
    X(IMAGE_ROBUSTNESS_FEATURES, ImageRobustnessFeatures)
    X(IMAGELESS_FRAMEBUFFER_FEATURES, ImagelessFramebufferFeatures)
    X(INDEX_TYPE_UINT8_FEATURES, IndexTypeUint8Features)
    X(INLINE_UNIFORM_BLOCK_FEATURES, InlineUniformBlockFeatures)
    X(LINE_RASTERIZATION_FEATURES, LineRasterizationFeatures)
    X(MAINTENANCE_4_FEATURES, Maintenance4Features)
    X(MAINTENANCE_5_FEATURES, Maintenance5Features)
    X(MAINTENANCE_6_FEATURES, Maintenance6Features)
    X(MULTIVIEW_FEATURES, MultiviewFeatures)
    X(PIPELINE_CREATION_CACHE_CONTROL_FEATURES, PipelineCreationCacheControlFeatures)
    X(PRIVATE_DATA_FEATURES, PrivateDataFeatures)
    X(PROTECTED_MEMORY_FEATURES, ProtectedMemoryFeatures)
    X(SAMPLER_YCBCR_CONVERSION_FEATURES, SamplerYcbcrConversionFeatures)
    X(SCALAR_BLOCK_LAYOUT_FEATURES, ScalarBlockLayoutFeatures)
    X(SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES, SeparateDepthStencilLayoutsFeatures)
    X(SHADER_ATOMIC_INT64_FEATURES, ShaderAtomicInt64Features)
    X(SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES, ShaderDemoteToHelperInvocationFeatures)
    X(SHADER_DRAW_PARAMETERS_FEATURES, ShaderDrawParametersFeatures)
    X(SHADER_FLOAT16_INT8_FEATURES, ShaderFloat16Int8Features)
    X(SHADER_INTEGER_DOT_PRODUCT_FEATURES, ShaderIntegerDotProductFeatures)
    X(SHADER_SUBGROUP_EXTENDED_TYPES_FEATURES, ShaderSubgroupExtendedTypesFeatures)
    X(SHADER_TERMINATE_INVOCATION_FEATURES, ShaderTerminateInvocationFeatures)
    X(SUBGROUP_SIZE_CONTROL_FEATURES, SubgroupSizeControlFeatures)
    X(SYNCHRONIZATION_2_FEATURES, Synchronization2Features)
    X(TEXTURE_COMPRESSION_ASTC_HDR_FEATURES, TextureCompressionASTCHDRFeatures)
    X(TIMELINE_SEMAPHORE_FEATURES, TimelineSemaphoreFeatures)
    X(UNIFORM_BUFFER_STANDARD_LAYOUT_FEATURES, UniformBufferStandardLayoutFeatures)
    X(VARIABLE_POINTERS_FEATURES, VariablePointersFeatures)
    X(VERTEX_ATTRIBUTE_DIVISOR_FEATURES, VertexAttributeDivisorFeatures)
    X(VULKAN_MEMORY_MODEL_FEATURES, VulkanMemoryModelFeatures)
    X(ZERO_INITIALIZE_WORKGROUP_MEMORY_FEATURES, ZeroInitializeWorkgroupMemoryFeatures)
    // Extensions
    X(4444_FORMATS_FEATURES_EXT, 4444FormatsFeaturesEXT)
    X(ACCELERATION_STRUCTURE_FEATURES_KHR, AccelerationStructureFeaturesKHR)
    X(ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT, AttachmentFeedbackLoopLayoutFeaturesEXT)
    X(BORDER_COLOR_SWIZZLE_FEATURES_EXT, BorderColorSwizzleFeaturesEXT)
    X(BUFFER_DEVICE_ADDRESS_FEATURES_EXT, BufferDeviceAddressFeaturesEXT)
    X(COLOR_WRITE_ENABLE_FEATURES_EXT, ColorWriteEnableFeaturesEXT)
    X(COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR, ComputeShaderDerivativesFeaturesKHR)
    X(CONDITIONAL_RENDERING_FEATURES_EXT, ConditionalRenderingFeaturesEXT)
    X(COOPERATIVE_MATRIX_FEATURES_KHR, CooperativeMatrixFeaturesKHR)
    X(COOPERATIVE_MATRIX_2_FEATURES_NV, CooperativeMatrix2FeaturesNV)
    X(CUSTOM_BORDER_COLOR_FEATURES_EXT, CustomBorderColorFeaturesEXT)
    X(DEPTH_BIAS_CONTROL_FEATURES_EXT, DepthBiasControlFeaturesEXT)
    X(DEPTH_CLIP_CONTROL_FEATURES_EXT, DepthClipControlFeaturesEXT)
    X(DEPTH_CLIP_ENABLE_FEATURES_EXT, DepthClipEnableFeaturesEXT)
    X(DESCRIPTOR_BUFFER_FEATURES_EXT, DescriptorBufferFeaturesEXT)
    X(DIAGNOSTICS_CONFIG_FEATURES_NV, DiagnosticsConfigFeaturesNV)
    X(EXTENDED_DYNAMIC_STATE_FEATURES_EXT, ExtendedDynamicStateFeaturesEXT)
    X(EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT, ExtendedDynamicState2FeaturesEXT)
    X(EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT, ExtendedDynamicState3FeaturesEXT)
    X(FAULT_FEATURES_EXT, FaultFeaturesEXT)
    X(FRAGMENT_SHADER_BARYCENTRIC_FEATURES_KHR, FragmentShaderBarycentricFeaturesKHR)
    X(FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT, FragmentShaderInterlockFeaturesEXT)
    X(FRAGMENT_SHADING_RATE_FEATURES_KHR, FragmentShadingRateFeaturesKHR)
    X(GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT, GraphicsPipelineLibraryFeaturesEXT)
    X(IMAGE_VIEW_MIN_LOD_FEATURES_EXT, ImageViewMinLodFeaturesEXT)
    X(MEMORY_PRIORITY_FEATURES_EXT, MemoryPriorityFeaturesEXT)
    X(MESH_SHADER_FEATURES_EXT, MeshShaderFeaturesEXT)
    X(MESH_SHADER_FEATURES_NV, MeshShaderFeaturesNV)
    X(MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT, MutableDescriptorTypeFeaturesEXT)
    X(OPTICAL_FLOW_FEATURES_NV, OpticalFlowFeaturesNV)
    X(PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT, PageableDeviceLocalMemoryFeaturesEXT)
    X(PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR, PipelineExecutablePropertiesFeaturesKHR)
    X(PRESENT_ID_FEATURES_KHR, PresentIdFeaturesKHR)
    X(PRESENT_MODE_FIFO_LATEST_READY_FEATURES_KHR, PresentModeFifoLatestReadyFeaturesKHR)
    X(PRESENT_WAIT_FEATURES_KHR, PresentWaitFeaturesKHR)
    X(PRIMITIVE_TOPOLOGY_LIST_RESTART_FEATURES_EXT, PrimitiveTopologyListRestartFeaturesEXT)
    X(PROVOKING_VERTEX_FEATURES_EXT, ProvokingVertexFeaturesEXT)
    X(RAY_QUERY_FEATURES_KHR, RayQueryFeaturesKHR)
    X(RAY_TRACING_MAINTENANCE_1_FEATURES_KHR, RayTracingMaintenance1FeaturesKHR)
    X(RAY_TRACING_PIPELINE_FEATURES_KHR, RayTracingPipelineFeaturesKHR)
    X(ROBUSTNESS_2_FEATURES_KHR, Robustness2FeaturesKHR)
    X(SHADER_ATOMIC_FLOAT_FEATURES_EXT, ShaderAtomicFloatFeaturesEXT)
    X(SHADER_ATOMIC_FLOAT_2_FEATURES_EXT, ShaderAtomicFloat2FeaturesEXT)
    X(SHADER_CLOCK_FEATURES_KHR, ShaderClockFeaturesKHR)
    X(SHADER_FLOAT8_FEATURES_EXT, ShaderFloat8FeaturesEXT)
    X(SHADER_IMAGE_ATOMIC_INT64_FEATURES_EXT, ShaderImageAtomicInt64FeaturesEXT)
    X(SHADER_MODULE_IDENTIFIER_FEATURES_EXT, ShaderModuleIdentifierFeaturesEXT)
    X(SHADER_OBJECT_FEATURES_EXT, ShaderObjectFeaturesEXT)
    X(SHADER_SM_BUILTINS_FEATURES_NV, ShaderSMBuiltinsFeaturesNV)
    X(SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR, SwapchainMaintenance1FeaturesKHR)
    X(TEXEL_BUFFER_ALIGNMENT_FEATURES_EXT, TexelBufferAlignmentFeaturesEXT)
    X(TRANSFORM_FEEDBACK_FEATURES_EXT, TransformFeedbackFeaturesEXT)
    X(VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT, VertexInputDynamicStateFeaturesEXT)
    X(WORKGROUP_MEMORY_EXPLICIT_LAYOUT_FEATURES_KHR, WorkgroupMemoryExplicitLayoutFeaturesKHR)
    X(YCBCR_IMAGE_ARRAYS_FEATURES_EXT, YcbcrImageArraysFeaturesEXT)
#undef X
    case kPresentMeteringFeatures: return sizeof(VkPhysicalDevicePresentMeteringFeaturesNV);
    default: return 0;
    }
}

// Writes through the kernel, which fails where a write of ours would crash: in read-only memory
bool write_pointer(const void** where, const void* value)
{
    const iovec from { &value, sizeof(value) }, to { where, sizeof(value) };
    return process_vm_writev(getpid(), &from, 1, &to, 1, 0) == ssize_t(sizeof(value));
}

bool has_struct(const void* chain, VkStructureType type)
{
    for (auto* s = static_cast<const VkBaseInStructure*>(chain); s; s = s->pNext)
        if (s->sType == type)
            return true;
    return false;
}
} // namespace

void apply_config()
{
    static std::once_flag once;
    std::call_once(once, [] {
        const auto& c = config();
        auto& s = g_settings;
        s.gpu = c.VulkanSpoofing.value_or_default();
        s.extensions = c.VulkanExtensionSpoofing.value_or_default();
        if (c.VulkanVRAM.has_value() && c.VulkanVRAM.value() > 0)
            s.vram = uint64_t(c.VulkanVRAM.value()) << 30;
        s.vendor = c.SpoofedVendorId.value_or_default();
        s.device = c.SpoofedDeviceId.value_or_default();
        if (c.TargetVendorId.has_value())
            s.target_vendor = c.TargetVendorId.value();
        if (c.TargetDeviceId.has_value())
            s.target_device = c.TargetDeviceId.value();
        s.name = c.SpoofedGPUName.value_or_default();
        if (s.gpu)
            LOG_INFO("spoofing: the game sees %s (%04x:%04x)", s.name.c_str(), s.vendor, s.device);
        if (s.extensions)
            LOG_INFO("spoofing: the game sees NVIDIA's extensions");
        if (s.vram)
            LOG_INFO("spoofing: the game sees %d GB of VRAM", c.VulkanVRAM.value());
    });
}

PFN_vkVoidFunction find_hook(const char* name)
{
    struct Hook
    {
        const char* name;
        PFN_vkVoidFunction function;
        bool enabled;
    };
#define NS_HOOK(name, enabled) { "vk" #name, reinterpret_cast<PFN_vkVoidFunction>(name), enabled }
    static const Hook hooks[] = { // not before apply_config, there is an instance by then
        NS_HOOK(GetPhysicalDeviceProperties, g_settings.gpu),
        NS_HOOK(GetPhysicalDeviceProperties2, g_settings.gpu),
        NS_HOOK(GetPhysicalDeviceProperties2KHR, g_settings.gpu),
        NS_HOOK(GetPhysicalDeviceMemoryProperties, g_settings.vram != 0),
        NS_HOOK(GetPhysicalDeviceMemoryProperties2, g_settings.vram != 0),
        NS_HOOK(GetPhysicalDeviceMemoryProperties2KHR, g_settings.vram != 0),
        NS_HOOK(EnumerateDeviceExtensionProperties, g_settings.extensions),
    };
#undef NS_HOOK
    for (const auto& hook : hooks)
        if (hook.enabled && std::strcmp(hook.name, name) == 0)
            return hook.function;
    return nullptr;
}

namespace
{
constexpr const char* kDriversDisable = "VK_LOADER_DRIVERS_DISABLE";
std::mutex g_drivers_mutex;
int g_drivers = 0; // how many need it at the moment
bool g_drivers_set = false;
} // namespace

WithoutNvidiaDriver::WithoutNvidiaDriver(const DeviceData& device)
{
    VkPhysicalDeviceProperties props;
    device.instance->GetPhysicalDeviceProperties(device.physical_device, &props);
    if (props.vendorID == 0x10DE)
        return;
    std::lock_guard lock(g_drivers_mutex);
    m_counted = true;
    // Not when somebody has set it, they know why
    if (g_drivers++ == 0)
        g_drivers_set = !std::getenv(kDriversDisable) && setenv(kDriversDisable, "*nvidia*", 1) == 0;
}
WithoutNvidiaDriver::~WithoutNvidiaDriver()
{
    if (!m_counted)
        return;
    std::lock_guard lock(g_drivers_mutex);
    if (--g_drivers == 0 && g_drivers_set)
        unsetenv(kDriversDisable);
}

void begin_skip() { t_skip++; }
void end_skip() { t_skip--; }
bool skipping() { return t_skip > 0; }

DeviceInfo::DeviceInfo(const InstanceData& instance, VkPhysicalDevice gpu, const VkDeviceCreateInfo& game) : m_info(game)
{
    std::vector<VkExtensionProperties> available;
    if (!g_settings.extensions || real_extensions(instance, gpu, available) != VK_SUCCESS)
    {
        copy_chain({});
        return;
    }

    std::vector<VkStructureType> removed;
    for (uint32_t i = 0; i < game.enabledExtensionCount; i++)
    {
        const char* name = game.ppEnabledExtensionNames[i];
        const auto* spoofed = std::find_if(std::begin(kExtensions), std::end(kExtensions),
                                           [&](const Extension& e) { return std::strcmp(e.name, name) == 0; });
        if (spoofed != std::end(kExtensions) && !contains(available, name))
        {
            LOG_INFO("spoofing: %s is left out, the driver doesn't have it", name);
            if (spoofed->features != VK_STRUCTURE_TYPE_MAX_ENUM)
                removed.push_back(spoofed->features);
            continue;
        }
        m_extensions.push_back(name);
    }

    // NVIDIA's DLSS asks games to enable this one, but it rules out FSR 4. Without its features nobody can use it, and
    // since Vulkan 1.2 what replaced it is always there. OptiScaler swaps the two before 1.2
    VkPhysicalDeviceProperties props;
    instance.GetPhysicalDeviceProperties(gpu, &props);
    if (std::min(instance.api_version, props.apiVersion) >= VK_API_VERSION_1_2 &&
        !has_struct(game.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT) &&
        std::erase_if(m_extensions, [](std::string_view name) { return name == VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME; }))
        LOG_INFO("spoofing: %s is left out, the game doesn't use it", VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);

    m_info.enabledExtensionCount = uint32_t(m_extensions.size());
    m_info.ppEnabledExtensionNames = m_extensions.data();
    copy_chain(removed);
}

void DeviceInfo::copy_chain(const std::vector<VkStructureType>& removed)
{
    const void** link = &m_info.pNext; // where the next struct that stays belongs
    bool copying = true;               // up to the first struct of unknown size, from there on it is the game's chain
    for (auto* s = static_cast<const VkBaseInStructure*>(m_info.pNext); s; s = s->pNext)
    {
        if (std::find(removed.begin(), removed.end(), s->sType) != removed.end())
        {
            if (copying)
                continue;
            if (const void* old = *link; write_pointer(link, s->pNext))
            {
                m_undo.emplace_back(link, old);
                continue;
            }
            LOG_WARN("spoofing: can't take struct %d out of the game's read-only chain", int(s->sType));
        }
        const size_t size = copying ? chain_struct_size(s->sType) : 0;
        if (size)
        {
            auto& copy = m_copies.emplace_back(new std::max_align_t[(size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t)]);
            std::memcpy(copy.get(), s, size);
            *link = copy.get();
            link = reinterpret_cast<const void**>(&reinterpret_cast<VkBaseInStructure*>(copy.get())->pNext);
            continue;
        }
        if (copying)
        {
            LOG_DEBUG("spoofing: struct %d of the game's chain is unknown, it isn't copied", int(s->sType));
            *link = s;
            copying = false;
        }
        link = const_cast<const void**>(reinterpret_cast<const void* const*>(&s->pNext));
    }
    if (copying)
        *link = nullptr; // what came last may have been removed
}

DeviceInfo::~DeviceInfo()
{
    for (auto it = m_undo.rbegin(); it != m_undo.rend(); ++it)
        write_pointer(it->first, it->second);
}
} // namespace ns::spoofing
