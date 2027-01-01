#pragma once

// The game's swapchain while frame generation is on. The game draws into images of ours and knows nothing of the driver's swapchain:
//
//   the game's thread   present(): copies the game's frame, has the generator make the ones before it and the menu drawn on all of
//                       them, all on the game's queue, and hands them over
//   "ns-ready"          waits for the GPU and notes when each frame was done
//   "ns-present"        decides when each frame is to be shown, copies it into an image of the driver's swapchain on a queue of ours and
//                       presents it. It may have to wait for the display, which is why it can't tell when the next one was done
//
// The frames are held back in one of two ways. With VK_EXT_present_timing everything is sent at once with the time it is for, and the
// compositor holds it. Without, "ns-present" waits before each present.

#include "framegen/clock.hpp"
#include "framegen/framegen.hpp"
#include "framegen/pacer.hpp"
#include "framegen/present_timing.hpp"
#include "framegen/resources.hpp"
#include "layer/low_latency.hpp"
#include "upscalers/gpu_time.hpp"

#include <array>
#include <condition_variable>
#include <deque>

namespace ns::framegen
{
class Swapchain
{
  public:
    // Why it can't be replaced, empty when it can
    static std::string problem(Output& output, const VkSwapchainCreateInfoKHR& info);

    Swapchain(Output& output, const VkSwapchainCreateInfoKHR& info); // no problem() with it
    ~Swapchain(); // the game is through with it
    Swapchain(const Swapchain&) = delete;
    VkResult create(VkSwapchainKHR old_driver); // once, before anything else
    VkSwapchainKHR retire();                    // there is a newer one. Returns the driver's
    void forget_driver() { m_forgotten = true; } // the game never destroyed it: its window may be gone, and the driver would crash

    VkSwapchainKHR handle() const { return reinterpret_cast<VkSwapchainKHR>(const_cast<Swapchain*>(this)); }
    VkResult images(uint32_t* count, VkImage* images) const;
    VkResult acquire(uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* index);
    void release(const uint32_t* indices, uint32_t count); // acquired ones that won't be presented
    // position: which one of the info's swapchains. The semaphores are waited for when wait is set
    VkResult present(VkQueue queue, const VkPresentInfoKHR& info, uint32_t position, bool wait);
    VkResult wait_for_present(uint64_t id, uint64_t timeout); // VK_KHR_present_wait
    VkResult state();                                         // VK_SUCCESS until it has to be made again
    void set_hdr_metadata(const VkHdrMetadataEXT& metadata);

  private:
    static constexpr size_t kPackets = 3; // one that is being recorded, one for the GPU, one that is being shown. plugin_sdk/DLSSG.md promises it
    static constexpr size_t kMaxQueued = 2;
    static constexpr size_t kCopies = 16;

    struct Proxy // what the game draws into
    {
        OwnedImage image;
        enum class State { Free, Acquired, Presented } state = State::Free;
        uint64_t freed = 0;
    };
    struct Packet // one of the game's frames with everything generated from it
    {
        std::array<OwnedImage, kMaxGenerated + 1> images; // the generated ones in their order, the last one is the game's
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore recorded = VK_NULL_HANDLE; // for the menu, which is drawn by another submit
        OwnedFlag skip;
        bool used = false;
        uint32_t proxy = 0, generated = 0;
        low_latency::Frame frame;
        uint64_t present_id = 0; // the game's own, 0 when it has none
        std::shared_ptr<Generator> generator;
        int input = -1;
        bool done = false;  // by the GPU, and when
        uint64_t ready = 0;
    };
    struct Copy // into an image of the driver
    {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore acquired = VK_NULL_HANDLE;
    };
    struct Driver
    {
        VkSwapchainKHR handle = VK_NULL_HANDLE;
        std::vector<VkImage> images;
        std::vector<VkSemaphore> copied; // for each image, free again once that was acquired
        VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
        uint32_t wanted_images = 0;
        bool timed = false;
    };

    // THE GAME'S THREAD
    bool ensure_recording(uint32_t family); // for presents from that queue family
    Packet* free_packet();                  // waits for one, null when the swapchain has to be made again
    bool record(Packet& packet, std::span<const VkSemaphore> waits);
    uint32_t generate(Packet& packet, std::span<const VkSemaphore> waits); // returns how many frames there are
    VkResult submit(VkQueue queue, std::span<const VkSemaphore> waits, VkCommandBuffer cmd, VkSemaphore signal, VkFence fence);
    void update_status(uint32_t generated);

    // OURS
    void run_ready();
    void run();
    void show(Packet& packet);
    bool ensure_driver(uint32_t generated, bool metered);
    uint64_t limited(uint64_t target, uint32_t count); // with the FPS limit
    bool at_refresh_rate(uint32_t count) const; // the display can't show more
    void compare_with_refresh(uint32_t count);
    VkResult create_driver(VkPresentModeKHR mode, uint32_t images, bool timed, VkSwapchainKHR old);
    void destroy_driver(Driver& driver);
    VkResult present_image(VkImage image, const low_latency::Shown& shown, bool wait, low_latency::Tech* tech);
    void poll_displayed(low_latency::Tech* tech);
    void stop();
    bool stopping();
    void fail(VkResult result);

    Output& m_output;
    DeviceData& m_device;
    VkSwapchainCreateInfoKHR m_info; // as the game wants it, without its chain and pointers
    std::vector<uint32_t> m_game_families;
    std::vector<VkFormat> m_view_formats;
    VkFormat m_format; // of the images we work with
    bool m_can_generate = false;
    VkExtent2D m_max_render {}; // for Target::inputs

    std::vector<Proxy> m_proxies;
    std::array<Packet, kPackets> m_packets;
    VkCommandPool m_pool = VK_NULL_HANDLE;
    uint32_t m_pool_family = VK_QUEUE_FAMILY_IGNORED;
    bool m_compute = false; // that family can do it
    uint64_t m_frames = 0, m_generated = 0; // presented by the game and made from them
    uint32_t m_last_count = 0;
    uint32_t m_without = 0; // frames in a row that nothing was generated for
    const char* m_why_none = ""; // generated for the last frame
    uint64_t m_last_generated = 0; // the last one that went to the generator
    uint64_t m_last_generator = 0; // its number
    std::string m_generate_error, m_generate_error_of; // and which generator had it
    std::unique_ptr<GpuTime> m_gpu_time; // from the first generated frame on
    float m_last_gpu_time = 0.0f;

    std::mutex m_mutex; // everything both threads use, which is from here on
    std::condition_variable m_changed;
    std::deque<Packet*> m_queue;  // the front one is being shown
    std::deque<Packet*> m_on_gpu; // those of them the GPU isn't done with
    std::array<bool, kPackets> m_busy {};
    uint64_t m_freed = 0;
    bool m_stop = false;
    VkResult m_result = VK_SUCCESS; // of the driver's swapchain, for the game
    uint64_t m_shown_id = 0;        // the game's id of its last frame that was shown, and when that is
    uint64_t m_shown_at = 0;
    std::optional<VkHdrMetadataEXT> m_hdr;
    bool m_hdr_changed = false;
    float m_output_fps = 0.0f, m_uneven = 0.0f;
    bool m_timed = false, m_capped = false;
    std::string m_timing_status; // m_timing_problem for the game's thread
    VkPresentModeKHR m_mode = VK_PRESENT_MODE_FIFO_KHR;
    std::thread m_thread, m_ready_thread;

    // Only ours
    Driver m_driver;
    bool m_forgotten = false; // m_driver stays
    PresentTiming m_timing;
    std::string m_timing_problem; // empty: the compositor can hold frames
    Pacer m_pacer;
    uint64_t m_metered_until = 0;
    uint64_t m_last_target = 0; // of the last present
    double m_late = 0;           // ns from when a present was meant to be shown until it was, on average. Only the compositor tells
    uint64_t m_refresh = 0;      // ns of the display, from when it couldn't show more
    uint32_t m_changing = 0;     // frames in a row that ask for a change of m_over_refresh
    bool m_over_refresh = false; // more frames than the display shows, and the game doesn't want V-Sync: nobody else should hold them
    VkCommandPool m_copy_pool = VK_NULL_HANDLE;
    std::array<Copy, kCopies> m_copies;
    size_t m_copy = 0;
    std::vector<VkSemaphore> m_old_semaphores; // a present may still wait for them
    uint64_t m_present_id = 0;
    std::array<std::pair<uint64_t, low_latency::Shown>, 64> m_waiting {}; // presents whose time isn't known yet, by id
    std::deque<uint64_t> m_presented, m_displayed;                        // the last times
};
} // namespace ns::framegen
