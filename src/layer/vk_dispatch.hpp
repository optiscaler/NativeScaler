#pragma once

#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ns
{
class Overlay;
namespace framegen
{
class Output;
}

#define NS_INSTANCE_FUNCTIONS(X)                                                                                     \
    X(DestroyInstance)                                                                                               \
    X(EnumerateDeviceExtensionProperties)                                                                            \
    X(EnumeratePhysicalDevices)                                                                                      \
    X(GetPhysicalDeviceFeatures2)                                                                                    \
    X(GetPhysicalDeviceFormatProperties)                                                                             \
    X(GetPhysicalDeviceMemoryProperties)                                                                             \
    X(GetPhysicalDeviceMemoryProperties2)                                                                            \
    X(GetPhysicalDeviceMemoryProperties2KHR)                                                                         \
    X(GetPhysicalDeviceProperties)                                                                                   \
    X(GetPhysicalDeviceProperties2)                                                                                  \
    X(GetPhysicalDeviceProperties2KHR)                                                                               \
    X(GetPhysicalDeviceQueueFamilyProperties)                                                                        \
    X(GetPhysicalDeviceSurfaceCapabilities2KHR)                                                                      \
    X(GetPhysicalDeviceSurfaceCapabilitiesKHR)                                                                       \
    X(GetPhysicalDeviceSurfacePresentModesKHR)                                                                       \
    X(GetPhysicalDeviceSurfaceSupportKHR)

#define NS_DEVICE_FUNCTIONS(X)                                                                                       \
    X(AcquireNextImage2KHR)                                                                                          \
    X(AcquireNextImageKHR)                                                                                           \
    X(AllocateCommandBuffers)                                                                                        \
    X(AllocateDescriptorSets)                                                                                        \
    X(AllocateMemory)                                                                                                \
    X(BeginCommandBuffer)                                                                                            \
    X(BindBufferMemory)                                                                                              \
    X(BindImageMemory)                                                                                               \
    X(CmdBeginRenderPass)                                                                                            \
    X(CmdBindDescriptorSets)                                                                                         \
    X(CmdBindPipeline)                                                                                               \
    X(CmdCopyImage)                                                                                                  \
    X(CmdDispatch)                                                                                                   \
    X(CmdEndRenderPass)                                                                                              \
    X(CmdPipelineBarrier)                                                                                            \
    X(CmdPushConstants)                                                                                              \
    X(CmdResetQueryPool)                                                                                             \
    X(CmdSetEvent)                                                                                                   \
    X(CmdWriteTimestamp)                                                                                             \
    X(CreateBuffer)                                                                                                  \
    X(CreateCommandPool)                                                                                             \
    X(CreateComputePipelines)                                                                                        \
    X(CreateDescriptorPool)                                                                                          \
    X(CreateDescriptorSetLayout)                                                                                     \
    X(CreateEvent)                                                                                                   \
    X(CreateFence)                                                                                                   \
    X(CreateFramebuffer)                                                                                             \
    X(CreateImage)                                                                                                   \
    X(CreateImageView)                                                                                               \
    X(CreatePipelineLayout)                                                                                          \
    X(CreateQueryPool)                                                                                               \
    X(CreateRenderPass)                                                                                              \
    X(CreateSampler)                                                                                                 \
    X(CreateSemaphore)                                                                                               \
    X(CreateShaderModule)                                                                                            \
    X(CreateSwapchainKHR)                                                                                            \
    X(DestroyBuffer)                                                                                                 \
    X(DestroyCommandPool)                                                                                            \
    X(DestroyDescriptorPool)                                                                                         \
    X(DestroyDescriptorSetLayout)                                                                                    \
    X(DestroyDevice)                                                                                                 \
    X(DestroyEvent)                                                                                                  \
    X(DestroyFence)                                                                                                  \
    X(DestroyFramebuffer)                                                                                            \
    X(DestroyImage)                                                                                                  \
    X(DestroyImageView)                                                                                              \
    X(DestroyPipeline)                                                                                               \
    X(DestroyPipelineLayout)                                                                                         \
    X(DestroyQueryPool)                                                                                              \
    X(DestroyRenderPass)                                                                                             \
    X(DestroySampler)                                                                                                \
    X(DestroySemaphore)                                                                                              \
    X(DestroyShaderModule)                                                                                           \
    X(DestroySwapchainKHR)                                                                                           \
    X(DeviceWaitIdle)                                                                                                \
    X(EndCommandBuffer)                                                                                              \
    X(FreeMemory)                                                                                                    \
    X(GetBufferMemoryRequirements)                                                                                   \
    X(GetCalibratedTimestampsKHR)                                                                                    \
    X(GetDeviceQueue)                                                                                                \
    X(GetDeviceQueue2)                                                                                               \
    X(GetEventStatus)                                                                                                \
    X(GetFenceStatus)                                                                                                \
    X(GetImageMemoryRequirements)                                                                                    \
    X(GetPastPresentationTimingEXT)                                                                                  \
    X(GetQueryPoolResults)                                                                                           \
    X(GetSwapchainImagesKHR)                                                                                         \
    X(GetSwapchainStatusKHR)                                                                                         \
    X(GetSwapchainTimeDomainPropertiesEXT)                                                                           \
    X(MapMemory)                                                                                                     \
    X(QueueBindSparse)                                                                                               \
    X(QueuePresentKHR)                                                                                               \
    X(QueueSubmit)                                                                                                   \
    X(QueueSubmit2)                                                                                                  \
    X(QueueSubmit2KHR)                                                                                               \
    X(QueueWaitIdle)                                                                                                 \
    X(ReleaseSwapchainImagesEXT)                                                                                     \
    X(ReleaseSwapchainImagesKHR)                                                                                     \
    X(ResetEvent)                                                                                                    \
    X(ResetFences)                                                                                                   \
    X(SetHdrMetadataEXT)                                                                                             \
    X(SetSwapchainPresentTimingQueueSizeEXT)                                                                         \
    X(UnmapMemory)                                                                                                   \
    X(UpdateDescriptorSets)                                                                                          \
    X(WaitForFences)                                                                                                 \
    X(WaitForPresent2KHR)                                                                                            \
    X(WaitForPresentKHR)

struct InstanceData
{
    VkInstance handle = VK_NULL_HANDLE;
    uint32_t api_version = VK_API_VERSION_1_0; // as passed down, which may be more than the game asked for
    std::vector<std::string> extensions;       // the same
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr = nullptr;
#define X(name) PFN_vk##name name = nullptr;
    NS_INSTANCE_FUNCTIONS(X)
#undef X
};

// One set of what an upscaler needs from the device, see device_features.hpp
struct FeatureSet
{
    std::string user, set;
    std::string missing; // empty when the device was created with all of it
};

// Next-layer functions of a device. Entries of extensions the game did not enable are null.
struct DeviceData
{
    VkDevice handle = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device = VK_NULL_HANDLE;
    std::shared_ptr<InstanceData> instance;
    PFN_vkGetDeviceProcAddr GetDeviceProcAddr = nullptr;
    PFN_vkSetDeviceLoaderData SetDeviceLoaderData = nullptr;
#define X(name) PFN_vk##name name = nullptr;
    NS_DEVICE_FUNCTIONS(X)
#undef X

    std::mutex queue_mutex;
    std::unordered_map<VkQueue, uint32_t> queue_families;

    // For games that present from a queue without graphics: the overlay then draws on this queue of the game's, on the thread
    // that presents. Null when every queue can draw. Whoever uses the queue holds the lock, see GraphicsQueueLock
    std::atomic<VkQueue> graphics_queue { VK_NULL_HANDLE };
    std::timed_mutex graphics_queue_mutex;
    uint32_t graphics_families = 0; // bits, only set when the device has queues of other families as well

    std::unique_ptr<Overlay> overlay; // null without VK_KHR_swapchain
    std::unique_ptr<framegen::Output> framegen; // null unless frame generation was on when the game started
    bool fsr4_ready = false;          // created with everything fsr4-vk needs
    bool fsr31_ready = false;         // the same for FSR 3.1, custom upscalers and post_process.cpp
    bool fsr31_fp16 = false;          // and with 16 bit types, which its faster shaders use
    bool buffer_device_address = false; // buffers can have an address, by the game or by us
    bool memory_device_address = false; // and their memory needs a flag for that
    std::vector<FeatureSet> feature_sets; // of everyone, also what couldn't be enabled
    bool fifo_latest_ready = false;   // the game enabled that present mode
    bool sampler_anisotropy = false;  // samplers may use anisotropic filtering, see sampler_overrides.cpp

    DeviceData();
    ~DeviceData();
    const FeatureSet* find_set(std::string_view user, std::string_view set) const; // names ignore the case, null for unknown ones
};

// Around the game's calls for a queue, does nothing for any but graphics_queue
class GraphicsQueueLock
{
  public:
    GraphicsQueueLock(DeviceData& device, VkQueue queue)
    {
        if (queue && queue == device.graphics_queue)
            m_lock = std::unique_lock(device.graphics_queue_mutex);
    }

  private:
    std::unique_lock<std::timed_mutex> m_lock;
};

std::shared_ptr<InstanceData> find_instance(VkPhysicalDevice gpu); // the handle that layers get
std::shared_ptr<DeviceData> find_device(VkDevice device); // null when it wasn't created through the layer
} // namespace ns
