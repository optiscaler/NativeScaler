#pragma once

// GPU time of one pass, from OptiScaler's GpuTime_Vk

#include "layer/vk_dispatch.hpp"

#include <array>
#include <cstdint>
#include <memory>

namespace ns
{
// Used from the thread that records the pass
class GpuTime
{
  public:
    struct Time
    {
        const char* name = "";
        float milliseconds = 0.0f; // 0: there is none yet
    };

    explicit GpuTime(std::shared_ptr<DeviceData> device);
    ~GpuTime(); // the GPU has to be done with it
    GpuTime(const GpuTime&) = delete;
    GpuTime& operator=(const GpuTime&) = delete;

    void start(VkCommandBuffer cmd);
    void end(VkCommandBuffer cmd, const char* name = "");
    void clear(); // the pass doesn't run
    // Of the newest finished run, the same one until the next finishes
    Time read();

  private:
    // More than the frames that can be in flight, a slot has to be done on the GPU before its reuse
    static constexpr uint32_t kSlots = 8;

    struct Slot
    {
        bool used = false;
        bool pending = false;
        uint64_t old_start = 0; // of the previous use, it's still returned until the GPU gets to the reset
        const char* name = "";
    };

    bool results(uint32_t slot, uint64_t (&timestamps)[2]) const;

    std::shared_ptr<DeviceData> m_device;
    VkQueryPool m_pool = VK_NULL_HANDLE; // none: no times
    float m_period = 1.0f;
    std::array<Slot, kSlots> m_slots {};
    uint32_t m_current = 0; // of the last start
    Time m_last;
};
} // namespace ns
