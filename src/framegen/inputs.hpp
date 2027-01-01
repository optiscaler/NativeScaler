#pragma once

// What the game's frames bring along for frame generation. So far from the upscaler's calls, OptiScaler's "OptiFG (Upscaler)". Another
// input would call capture() from its own calls.

#include "framegen/resources.hpp"

#include <array>
#include <atomic>
#include <mutex>
#include <unordered_map>

namespace ns::framegen
{
struct CaptureInfo
{
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    Image depth, motion; // the game's, in SHADER_READ_ONLY_OPTIMAL. Without views
    VkImageAspectFlags depth_aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    FrameData data; // everything but the images, with the sizes of their used parts
};

class Inputs
{
  public:
    explicit Inputs(DeviceData& device, std::span<const uint32_t> families);
    ~Inputs(); // the device is idle

    void capture(const CaptureInfo& info); // while the game records the command buffer
    // One batch of a submit: what is in it, and what it signals
    void submitted(std::span<const VkCommandBuffer> buffers, std::span<const VkSemaphore> signals);

    // For a present with these semaphores: the newest frame that was submitted before them. The next one may be already as well. -1 when
    // there is none that wasn't taken yet
    int take(std::span<const VkSemaphore> waits);
    const FrameData& data(int slot) const { return m_slots[size_t(slot)].data; }
    void release(int slot); // the GPU is through with what it was taken for
    void generator_gone();  // the one that got these images so far

  private:
    struct Slot
    {
        enum class State { Free, Recorded, Submitted, Taken } state = State::Free;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        uint64_t number = 0;
        uint64_t batch = 0; // it was submitted with
        OwnedImage depth, motion;
        FrameData data;
    };
    struct Pass // one dispatch, used again after a number of captures. There is nothing to ask whether the GPU is through with one
    {
        std::array<VkDescriptorSet, 2> sets {};
        std::array<VkImageView, 2> views {};
    };
    bool ensure_pipeline();
    bool ensure_image(OwnedImage& image, VkFormat format, VkExtent2D size);
    void forget_images();

    DeviceData& m_device;
    std::vector<uint32_t> m_families;
    std::mutex m_mutex;
    std::array<Slot, 6> m_slots;
    std::array<Pass, 24> m_passes;
    struct Old
    {
        OwnedImage image;
        uint64_t number;
    };
    std::vector<Old> m_old;     // images that became too small
    uint64_t m_forget_until = 0; // those from before that capture aren't known to the generator
    uint64_t m_captures = 0;
    std::atomic<bool> m_used { false }; // whether submitted() has to look at anything
    uint64_t m_batches = 0;
    std::unordered_map<VkSemaphore, uint64_t> m_signals; // the last batch that signals it
    uint32_t m_unseen = 0; // captures in a row that were never seen in a submit: the game records them in secondary command buffers
    bool m_failed = false;
    VkDescriptorSetLayout m_set_layout = VK_NULL_HANDLE;
    VkPipelineLayout m_layout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
};
} // namespace ns::framegen
