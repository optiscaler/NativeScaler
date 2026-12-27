// Prints what a program sees of its GPU, to compare with and without the layer, and creates a device as a game with DLSS does.
//
//   --api=10|11|13      version of the instance. With 10 everything goes through VK_KHR_get_physical_device_properties2
//   --device            creates a device with the NVIDIA extensions that are listed, and with these the chain has
//     --address-ext     the features of VK_EXT_buffer_device_address, when the GPU lists it
//     --unknown         a struct NativeScaler doesn't know the size of, in front of the others
//     --read-only       everything the create info points to is in read-only memory
//
// With VK_LAYER_NATIVESCALER_probe below, NS_PROBE_HIDE=EXTENSION takes one from the driver, and what gets to the driver is printed.

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <vector>

static int failures = 0;
static void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

static VkInstance instance;
template <typename T> static T load(const char* name) { return reinterpret_cast<T>(vkGetInstanceProcAddr(instance, name)); }

static void print(const char* from, const VkPhysicalDeviceProperties& p)
{
    std::printf("%s: %04x:%04x '%s', driver version %08x, API %08x, type %d\n", from, p.vendorID, p.deviceID, p.deviceName,
                p.driverVersion, p.apiVersion, int(p.deviceType));
}

static void print(const char* from, const VkPhysicalDeviceMemoryProperties& m)
{
    std::printf("%s:", from);
    for (uint32_t i = 0; i < m.memoryHeapCount; i++)
        std::printf(" %llu MB (flags %x)", static_cast<unsigned long long>(m.memoryHeaps[i].size >> 20), m.memoryHeaps[i].flags);
    std::printf(", %u types\n", m.memoryTypeCount);
}

static void print_gpu(VkPhysicalDevice gpu, int api)
{
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu, &props);
    print("Properties", props);
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(gpu, &memory);
    print("MemoryProperties", memory);

    const std::string suffix = api == 10 ? "2KHR" : "2";
    const auto get = load<PFN_vkGetPhysicalDeviceProperties2>(("vkGetPhysicalDeviceProperties" + suffix).c_str());
    const auto get_memory = load<PFN_vkGetPhysicalDeviceMemoryProperties2>(("vkGetPhysicalDeviceMemoryProperties" + suffix).c_str());
    VkPhysicalDeviceIDProperties id { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
    VkPhysicalDeviceDriverProperties driver { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES, &id };
    VkPhysicalDeviceVulkan12Properties v12 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES, &id };
    for (void* chain : { static_cast<void*>(&driver), static_cast<void*>(&v12) })
    {
        if (chain == &v12 && api < 12)
            continue;
        VkPhysicalDeviceProperties2 props2 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, chain };
        get(gpu, &props2);
        print(("Properties" + suffix).c_str(), props2.properties);
        if (chain == &v12)
            std::printf("Vulkan12Properties: driver %d '%s' '%s'\n", int(v12.driverID), v12.driverName, v12.driverInfo);
        else
            std::printf("DriverProperties: driver %d '%s' '%s'\n", int(driver.driverID), driver.driverName, driver.driverInfo);
        std::printf("UUID: ");
        for (const auto byte : id.deviceUUID)
            std::printf("%02x", byte);
        std::printf("\n");
    }
    VkPhysicalDeviceMemoryProperties2 memory2 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2 };
    get_memory(gpu, &memory2);
    print(("MemoryProperties" + suffix).c_str(), memory2.memoryProperties);
}

static std::vector<VkExtensionProperties> list_extensions(VkPhysicalDevice gpu)
{
    uint32_t count = 0;
    check(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr) == VK_SUCCESS, "number of extensions");
    std::vector<VkExtensionProperties> list(count + 1);
    uint32_t written = count + 1;
    check(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &written, list.data()) == VK_SUCCESS && written == count, "with room for one more");
    written = count;
    check(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &written, list.data()) == VK_SUCCESS && written == count, "with the exact room");
    for (const uint32_t room : { count - 1, 1u, 0u })
    {
        std::vector<VkExtensionProperties> less(room + 1);
        std::memset(static_cast<void*>(&less[room]), 0x55, sizeof(less[room]));
        written = room;
        const auto result = vkEnumerateDeviceExtensionProperties(gpu, nullptr, &written, less.data());
        const auto* guard = reinterpret_cast<const unsigned char*>(&less[room]);
        check(result == VK_INCOMPLETE && written == room && std::all_of(guard, guard + sizeof(less[room]), [](unsigned char c) { return c == 0x55; }) &&
                  std::memcmp(less.data(), list.data(), room * sizeof(less[0])) == 0, "with too little room");
    }
    list.resize(count);
    for (size_t i = 0; i < list.size(); i++)
        for (size_t j = 0; j < i; j++)
            if (!std::strcmp(list[i].extensionName, list[j].extensionName))
                check(false, "every extension once");

    for (const char* layer : { "VK_LAYER_NATIVESCALER_overlay", "VK_LAYER_KHRONOS_validation", "VK_LAYER_none" })
    {
        count = 0;
        const auto result = vkEnumerateDeviceExtensionProperties(gpu, layer, &count, nullptr);
        std::printf("extensions of %s: %d, %u\n", layer, result, count);
    }
    for (const auto& extension : list)
        std::printf("  %s %u\n", extension.extensionName, extension.specVersion);
    return list;
}

// What the create info points to, in one block that can be made read-only
class Memory
{
  public:
    template <typename T> T* put(const T& value)
    {
        m_used = (m_used + 15) & ~size_t(15);
        auto* copy = reinterpret_cast<T*>(m_data + m_used);
        std::memcpy(static_cast<void*>(copy), &value, sizeof(T));
        m_used += sizeof(T);
        return copy;
    }
    void protect() { check(mprotect(m_data, kSize, PROT_READ) == 0, "read-only memory"); }
    std::vector<char> bytes() const { return { m_data, m_data + m_used }; }

  private:
    static constexpr size_t kSize = 65536;
    char* m_data = static_cast<char*>(mmap(nullptr, kSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    size_t m_used = 0;
};

static void create_device(VkPhysicalDevice gpu, const std::vector<VkExtensionProperties>& list, bool address_ext, bool unknown, bool read_only)
{
    const auto listed = [&](std::string_view name) {
        return std::any_of(list.begin(), list.end(), [&](const auto& e) { return name == e.extensionName; });
    };
    std::vector<const char*> extensions;
    for (const char* name : { "VK_NVX_binary_import", "VK_NVX_image_view_handle", "VK_NVX_multiview_per_view_attributes", "VK_NV_low_latency",
                              "VK_EXT_buffer_device_address", "VK_KHR_push_descriptor" })
        if (listed(name))
            extensions.push_back(name);
    if (unknown)
        extensions.push_back(VK_EXT_IMAGE_2D_VIEW_OF_3D_EXTENSION_NAME);

    // Between two others, and what comes behind it has to stay too
    Memory memory;
    VkPhysicalDeviceShaderDrawParametersFeatures last { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES };
    last.shaderDrawParameters = VK_TRUE;
    void* chain = memory.put(last);
    if (address_ext && listed(VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME))
    {
        VkPhysicalDeviceBufferDeviceAddressFeaturesEXT address { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT, chain };
        address.bufferDeviceAddress = VK_TRUE;
        chain = memory.put(address);
    }
    if (unknown)
    {
        VkPhysicalDeviceImage2DViewOf3DFeaturesEXT views { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_2D_VIEW_OF_3D_FEATURES_EXT, chain };
        views.image2DViewOf3D = VK_TRUE;
        chain = memory.put(views);
    }
    VkPhysicalDeviceFeatures2 features { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, chain };
    features.features.samplerAnisotropy = VK_TRUE;
    chain = memory.put(features);

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, chain };
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = uint32_t(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    if (read_only)
        memory.protect();
    const auto before = memory.bytes();
    VkDevice device = VK_NULL_HANDLE;
    const VkResult result = vkCreateDevice(gpu, &info, nullptr, &device);
    std::printf("vkCreateDevice with %zu extensions: %d\n", extensions.size(), result);
    check(result == VK_SUCCESS, "device");
    check(before == memory.bytes(), "the program's chain is as it was");
    if (result != VK_SUCCESS)
        return;
    for (const char* name : { "vkCreateCuModuleNVX", "vkCmdCuLaunchKernelNVX", "vkGetImageViewHandleNVX", "vkGetImageViewAddressNVX",
                              "vkGetBufferDeviceAddressEXT", "vkCmdPushDescriptorSetKHR", "vkGetPhysicalDeviceProperties" })
        std::printf("  vkGetDeviceProcAddr(%s): %s\n", name, vkGetDeviceProcAddr(device, name) ? "yes" : "null");
    vkDestroyDevice(device, nullptr);
}

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    int api = 13;
    bool device = false, address_ext = false, unknown = false, read_only = false;
    for (int i = 1; i < argc; i++)
    {
        const std::string_view arg = argv[i];
        if (arg.starts_with("--api="))
            api = std::atoi(argv[i] + 6);
        else if (arg == "--device")
            device = true;
        else if (arg == "--address-ext")
            address_ext = true;
        else if (arg == "--unknown")
            unknown = true;
        else if (arg == "--read-only")
            read_only = true;
        else
            return std::fprintf(stderr, "unknown option %s\n", argv[i]), 2;
    }

    VkApplicationInfo app { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.apiVersion = VK_MAKE_API_VERSION(0, api / 10, api % 10, 0);
    const char* extension = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    VkInstanceCreateInfo info { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = api == 10;
    info.ppEnabledExtensionNames = &extension;
    if (vkCreateInstance(&info, nullptr, &instance) != VK_SUCCESS)
        return 2;
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> gpus(count);
    vkEnumeratePhysicalDevices(instance, &count, gpus.data());
    for (const auto gpu : gpus)
    {
        print_gpu(gpu, api);
        const auto extensions = list_extensions(gpu);
        if (device)
            create_device(gpu, extensions, address_ext, unknown, read_only);
    }
    vkDestroyInstance(instance, nullptr);
    return failures != 0;
}
