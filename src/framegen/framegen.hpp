#pragma once

// Frame generation. There is one swapchain for every generator, so unlike in OptiScaler there is no FGOutput to choose. The parts are
//   inputs.hpp      what the game's frames bring along, from the upscaler's calls
//   generator.hpp   what makes the frames: FSR 3.1, and libraries with DLSSG's API
//   swapchain.hpp   takes the game's presents and shows everything in time
// and this is what the layer, the upscaler and the menu see of it. FGInput counts from when the game starts: without it
// none of this exists, and the game has the driver's swapchain.

#include "core/config.hpp"
#include "framegen/generator.hpp"
#include "framegen/inputs.hpp"
#include "layer/vk_dispatch.hpp"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace ns
{
struct FeatureUser;
}

namespace ns::framegen
{
class Swapchain;

void decide();       // before the first instance is created
bool active();       // whether this game runs with it
void apply_config(); // the settings that can change while it runs
void generators_changed(); // a plugin has registered one, which may be the one in the config. From any thread
// What replaces the swapchain functions of the next layer, null for others. Only when it is active
PFN_vkVoidFunction find_hook(const char* name);

// DEVICE CREATION -----------------------------
struct QueueChoice
{
    uint32_t family = 0;
    uint32_t present = 0, signal = 0; // indices in the family, the same when there was only one left
};
// The game's create info with a queue or two more, of their own for the thread that presents. At best from a family without graphics:
// what runs there doesn't wait for the game's next frame
class MoreQueues
{
  public:
    MoreQueues(const InstanceData& instance, VkPhysicalDevice gpu, const VkDeviceCreateInfo& game);
    MoreQueues(const MoreQueues&) = delete;
    const VkDeviceCreateInfo& info() const { return m_info; }
    const std::optional<QueueChoice>& choice() const { return m_choice; } // none: all are in use

  private:
    VkDeviceCreateInfo m_info;
    std::vector<VkDeviceQueueCreateInfo> m_queues;
    std::vector<float> m_priorities;
    std::optional<QueueChoice> m_choice;
};
std::string unsupported_extension(const VkDeviceCreateInfo& game); // one that needs the driver's own swapchain, empty when there is none

// FOR THE MENU -----------------------------
struct Status
{
    bool swapchain = false;  // there is one of ours
    uint32_t generated = 0;  // for each of the game's frames right now, 0 while it is off
    std::string problem;     // why there is no swapchain or nothing is generated, empty when all is well
    bool starting = false;   // the generator is being made
    bool timed = false;      // the compositor holds the frames, otherwise we wait
    std::string timing_problem; // why it can't
    bool vsync = false;      // and the present mode makes them wait for the display as well
    bool capped = false;     // V-Sync slows the game down, the output is at the display's refresh rate
    float output_fps = 0.0f; // of everything that is presented, 0 while nothing is generated
    float gpu_time = 0.0f;   // milliseconds, of all frames generated for one of the game's
    float uneven = 0.0f;     // milliseconds, how much the time between two shown frames differs from the usual one. 0: nobody tells
};
Status status();
// The times between what was shown, generated frames too, since the last call. In milliseconds, for the graph. Nothing while none are generated
std::vector<float> take_intervals();
void add_shown(uint64_t time); // when a present is to be shown, 0 when nothing is generated
uint32_t presents_per_frame(); // of the game, for the FPS limit. 1 without generated frames
void set_presents_per_frame(uint32_t count);
void publish(const Status& status); // the swapchain that presented last
std::string problem(const GeneratorEntry& entry); // as it has it, for the device of the last swapchain. Empty without one

struct Settings
{
    bool enabled = false;
    uint32_t count = 1; // generated frames
    std::string generator;
    uint32_t options = 0; // of the generator, as in Target
    bool fixed_inputs = false; // as the generator's entry
    bool skip_reset = false;
    bool operator==(const Settings&) const = default;
};
Settings settings();

// DEVICE -----------------------------
class Output
{
  public:
    struct Queue
    {
        VkQueue handle = VK_NULL_HANDLE;
        std::mutex mutex;
    };

    Output(std::shared_ptr<DeviceData> device, const std::optional<QueueChoice>& queues, std::vector<uint32_t> game_families, std::string problem);
    ~Output(); // the device is idle

    DeviceData& device() { return m_device; }
    std::shared_ptr<DeviceData> shared_device() const { return m_shared.lock(); }
    uint32_t queue_family() const { return m_family; }
    Queue& present_queue() { return m_present; }
    Queue& signal_queue() { return m_signal_is_present ? m_present : m_signal; } // for the semaphores the game acquires with
    std::span<const uint32_t> families() const { return m_families; }             // that use our images
    Inputs& inputs() { return m_inputs; }

    // From the upscaler: a frame that will be presented
    void capture(const CaptureInfo& info);
    // The one for the target. Null while it is being made, or when that failed
    std::shared_ptr<Generator> generator(const Target& target);
    uint64_t generator_number() const { return m_generator_number; } // another one for each
    std::string generator_problem() const; // of the selected one
    bool generator_ran(bool worked); // after each generate() that didn't skip. True when another one takes over
    // Images that generators get, see Image. What a generator has seen comes back here and is used again
    bool take_image(OwnedImage& image, VkFormat format, VkExtent2D size, VkImageUsageFlags usage);
    void mark_seen(OwnedImage& image) { image.seen_by = m_generator_number; } // by the one that generator() returned
    void give_back(OwnedImage& image); // the GPU is through with it
    bool take_flag(OwnedFlag& flag);
    void give_back(OwnedFlag& flag);
    bool generator_starting() const { return m_starting; }

    // The game's swapchains. False when it can't be one of ours, it gets the driver's then
    bool create_swapchain(const VkSwapchainCreateInfoKHR& info, VkSwapchainKHR& swapchain, VkResult& result);
    std::shared_ptr<Swapchain> find(VkSwapchainKHR swapchain);
    bool destroy_swapchain(VkSwapchainKHR swapchain); // false when it isn't ours
    // What the driver has for one of ours, which is retired with it. The same handle for others
    VkSwapchainKHR retire(VkSwapchainKHR swapchain);

    // vkDeviceWaitIdle needs all queues of the device, the game doesn't know about these
    std::pair<std::unique_lock<std::mutex>, std::unique_lock<std::mutex>> lock_queues();

  private:
    bool go_back(const std::string& failed, const std::string& why); // with m_generator_mutex
    void report_missing();

    DeviceData& m_device;
    std::weak_ptr<DeviceData> m_shared;
    std::vector<uint32_t> m_families;
    std::string m_problem;
    uint32_t m_family = 0;
    Queue m_present, m_signal;
    bool m_signal_is_present = false;
    Inputs m_inputs;

    std::mutex m_mutex; // the swapchains
    std::map<VkSwapchainKHR, std::shared_ptr<Swapchain>> m_swapchains;

    mutable std::mutex m_generator_mutex;
    std::shared_ptr<Generator> m_generator;
    Target m_target;         // that m_generator is for, or the one being made, or the one that failed
    std::string m_name, m_generator_error;
    bool m_new_error = false;   // not shown yet
    std::string m_working_name; // the last one that has generated something, and what was in the config for it
    Option<std::string> m_working_option { "" };
    std::thread m_worker;
    std::atomic<bool> m_starting { false };
    std::atomic<uint64_t> m_generator_number { 1 };

    std::mutex m_pool_mutex;
    std::vector<OwnedImage> m_images; // that the generator knows and nobody uses
    std::vector<OwnedFlag> m_flags;
};
} // namespace ns::framegen
