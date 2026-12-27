// The text an upscaler lists its Vulkan features in, and the table of them. Without a GPU:
//   testrequirements           every case below, 0 when all are right
//   testrequirements FILE      what is read from yours

#include "layer/vulkan_requirements.hpp"

#include <cstdio>
#include <fstream>
#include <iterator>

static int failures = 0;
#define EXPECT(x)                                                                                                    \
    do                                                                                                               \
    {                                                                                                                \
        if (!(x))                                                                                                    \
        {                                                                                                            \
            std::printf("line %d: %s\n", __LINE__, #x);                                                              \
            failures++;                                                                                              \
        }                                                                                                            \
    } while (0)

using ns::find_vulkan_feature;
using ns::parse_vulkan_requirements;
using Structure = ns::VulkanFeatureStruct;

static int show(const char* file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return std::printf("can't read %s\n", file), 1;
    bool usable = true;
    for (const auto& set : parse_vulkan_requirements(std::string { std::istreambuf_iterator<char>(in), {} }))
    {
        std::printf("[%s] Vulkan %u.%u\n", set.name.c_str(), VK_API_VERSION_MAJOR(set.api_version), VK_API_VERSION_MINOR(set.api_version));
        for (const auto& name : set.instance_extensions)
            std::printf("  instance extension %s\n", name.c_str());
        for (const auto& name : set.device_extensions)
            std::printf("  device extension %s\n", name.c_str());
        for (const auto& feature : set.features)
            std::printf("  %s\n", feature.name().c_str());
        if (!set.error.empty())
            std::printf("  can't be used: %s\n", set.error.c_str());
        usable = usable && set.error.empty();
    }
    return !usable;
}

static void test_table()
{
#define CHECK_FEATURE(T, member, s_type)                                                                             \
    do                                                                                                               \
    {                                                                                                                \
        const auto feature = find_vulkan_feature(#T "::" #member);                                                   \
        EXPECT(feature && feature->name() == #T "::" #member);                                                       \
        EXPECT(feature && feature->structure->type == s_type && feature->structure->size() == sizeof(T));            \
        EXPECT(feature && Structure::offset(feature->index) == offsetof(T, member));                                 \
    } while (0)
    CHECK_FEATURE(VkPhysicalDeviceSynchronization2Features, synchronization2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES);
    CHECK_FEATURE(VkPhysicalDeviceSubgroupSizeControlFeatures, computeFullSubgroups,
                  VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES);
    CHECK_FEATURE(VkPhysicalDeviceDescriptorBufferFeaturesEXT, descriptorBufferPushDescriptors,
                  VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT);
    CHECK_FEATURE(VkPhysicalDeviceCooperativeMatrixFeaturesKHR, cooperativeMatrix,
                  VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR);
#undef CHECK_FEATURE

    // Inside of VkPhysicalDeviceFeatures2
    const auto core = find_vulkan_feature("VkPhysicalDeviceFeatures::inheritedQueries");
    EXPECT(core && core->structure->type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 && !core->combined);
    EXPECT(core && core->structure->size() == sizeof(VkPhysicalDeviceFeatures2));
    EXPECT(core && Structure::offset(core->index) ==
                       offsetof(VkPhysicalDeviceFeatures2, features) + offsetof(VkPhysicalDeviceFeatures, inheritedQueries));

    // One feature with four names
    const auto float16 = find_vulkan_feature("VkPhysicalDeviceShaderFloat16Int8Features::shaderFloat16");
    EXPECT(float16 && float16->combined && float16->combined->type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    EXPECT(float16 && Structure::offset(float16->combined_index) == offsetof(VkPhysicalDeviceVulkan12Features, shaderFloat16));
    EXPECT(float16 == find_vulkan_feature("VkPhysicalDeviceShaderFloat16Int8FeaturesKHR::shaderFloat16"));
    EXPECT(float16 == find_vulkan_feature("VkPhysicalDeviceFloat16Int8FeaturesKHR::shaderFloat16"));
    EXPECT(float16 == find_vulkan_feature("VkPhysicalDeviceVulkan12Features::shaderFloat16"));

    // The extension has no struct for it
    const auto push = find_vulkan_feature("VkPhysicalDeviceVulkan14Features::pushDescriptor");
    EXPECT(push && push->structure->type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES && !push->combined);
    // Not the promoted one, that is another struct
    const auto address = find_vulkan_feature("VkPhysicalDeviceBufferDeviceAddressFeaturesEXT::bufferDeviceAddress");
    EXPECT(address && !address->combined &&
           address->structure->type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT);

    for (const char* name : { "", "::", "synchronization2", "VkPhysicalDeviceSynchronization2Features",
                              "VkPhysicalDeviceSynchronization2Features::", "VkPhysicalDeviceSynchronization2Features::synchronization",
                              "::synchronization2", "VkPhysicalDeviceSynchronization2Features::pNext", "VkPhysicalDeviceVulkan12Properties::driverID" })
        EXPECT(!find_vulkan_feature(name));
}

static void test_parser()
{
    const auto sets = parse_vulkan_requirements("\xef\xbb\xbf; comment\r\n"
                                                "[Base]\r\n"
                                                "ApiVersion = 1.3\r\n"
                                                "InstanceExtensions=VK_KHR_get_surface_capabilities2\r\n"
                                                "DeviceExtensions=VK_EXT_descriptor_buffer, VK_KHR_swapchain,\r\n"
                                                "\r\n"
                                                "Features=VkPhysicalDeviceSynchronization2Features::synchronization2\r\n"
                                                "features = VkPhysicalDeviceVulkan13Features::synchronization2 , VkPhysicalDeviceFeatures::shaderInt16\r\n"
                                                "[ FP8 model ]\r\n"
                                                "# comment\r\n"
                                                "[base]\r\n"
                                                "ApiVersion=1.1\r\n"
                                                "DeviceExtensions=VK_KHR_swapchain,VK_KHR_present_id");
    EXPECT(sets.size() == 2);
    if (sets.size() == 2)
    {
        const auto& base = sets[0];
        EXPECT(base.name == "Base" && base.error.empty() && base.api_version == VK_API_VERSION_1_3); // the highest
        EXPECT(base.instance_extensions == std::vector<std::string> { "VK_KHR_get_surface_capabilities2" });
        EXPECT((base.device_extensions == std::vector<std::string> { "VK_EXT_descriptor_buffer", "VK_KHR_swapchain", "VK_KHR_present_id" }));
        EXPECT(base.features.size() == 2 && base.features[0].name() == "VkPhysicalDeviceSynchronization2Features::synchronization2" &&
               base.features[1].name() == "VkPhysicalDeviceFeatures::shaderInt16");
        EXPECT(sets[1].name == "FP8 model" && sets[1].error.empty() && sets[1].api_version == VK_API_VERSION_1_0);
    }

    EXPECT(parse_vulkan_requirements("").empty());
    EXPECT(parse_vulkan_requirements("; nothing\n\n").empty());

    // A mistake is one of its set only
    const auto mixed = parse_vulkan_requirements("[A]\nFeatures=VkPhysicalDeviceNewFeaturesEXT::one, VkPhysicalDeviceFeatures::two\n[B]\nApiVersion=1.2\n");
    EXPECT(mixed.size() == 2 && mixed[0].error == "unknown feature VkPhysicalDeviceNewFeaturesEXT::one, unknown feature VkPhysicalDeviceFeatures::two");
    EXPECT(mixed.size() == 2 && mixed[1].error.empty() && mixed[1].api_version == VK_API_VERSION_1_2);

    for (const char* text : { "[A]\nApiVersion=", "[A]\nApiVersion=1", "[A]\nApiVersion=1.", "[A]\nApiVersion=1.3.0", "[A]\nApiVersion=auto",
                              "[A]\nApiVersion=-1.3", "[A]\nApiVersion=2.0", "[A]\nApiVersion=1.1024", "[A]\nApiVersion=1.99999999999",
                              "[A]\nDeviceExtensions=descriptor_buffer", "[A]\nDeviceExtensions=VK_KHR_swapchain VK_KHR_present_id",
                              "[A]\nQueues=2", "[A]\nFeatures", "[A]\n=", "[A", "[]", "[", "Features=", "x" })
    {
        const auto wrong = parse_vulkan_requirements(text);
        EXPECT(wrong.size() == 1 && !wrong[0].error.empty());
        if (wrong.size() != 1 || wrong[0].error.empty())
            std::printf("  with %s\n", text);
    }
}

int main(int argc, char** argv)
{
    if (argc > 1)
        return show(argv[1]);
    test_table();
    test_parser();
    std::printf("%d failed\n", failures);
    return failures != 0;
}
