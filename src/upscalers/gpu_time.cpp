#include "upscalers/gpu_time.hpp"

namespace ns
{
GpuTime::GpuTime(std::shared_ptr<DeviceData> device) : m_device(std::move(device))
{
    VkPhysicalDeviceProperties props;
    m_device->instance->GetPhysicalDeviceProperties(m_device->physical_device, &props);
    m_period = props.limits.timestampPeriod;

    VkQueryPoolCreateInfo info { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = kSlots * 2;
    if (m_device->CreateQueryPool(m_device->handle, &info, nullptr, &m_pool) != VK_SUCCESS)
        m_pool = VK_NULL_HANDLE;
}

GpuTime::~GpuTime() { m_device->DestroyQueryPool(m_device->handle, m_pool, nullptr); }

bool GpuTime::results(uint32_t slot, uint64_t (&timestamps)[2]) const
{
    return m_device->GetQueryPoolResults(m_device->handle, m_pool, slot * 2, 2, sizeof(timestamps), timestamps,
                                         sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
}

void GpuTime::start(VkCommandBuffer cmd)
{
    if (!m_pool)
        return;
    m_current = (m_current + 1) % kSlots;
    auto& slot = m_slots[m_current];
    slot.pending = false;
    // Unused queries can't be read
    if (uint64_t timestamps[2] {}; slot.used && results(m_current, timestamps))
        slot.old_start = timestamps[0];

    m_device->CmdResetQueryPool(cmd, m_pool, m_current * 2, 2);
    m_device->CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, m_pool, m_current * 2);
}

void GpuTime::end(VkCommandBuffer cmd, const char* name)
{
    if (!m_pool)
        return;
    m_device->CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, m_pool, m_current * 2 + 1);
    auto& slot = m_slots[m_current];
    slot.used = slot.pending = true;
    slot.name = name;
}

void GpuTime::clear()
{
    for (auto& slot : m_slots)
        slot.pending = false;
    m_last = {};
}

GpuTime::Time GpuTime::read()
{
    // Newest first, the ones older than a finished one aren't needed anymore. The last two could be not submitted yet,
    // their queries can't be read before the first reset
    bool found = false;
    for (uint32_t age = 2; age < kSlots; age++)
    {
        const uint32_t index = (m_current + kSlots - age) % kSlots;
        auto& slot = m_slots[index];
        if (!slot.pending)
            continue;
        if (found)
        {
            slot.pending = false;
            continue;
        }

        uint64_t timestamps[2] {};
        if (!results(index, timestamps) || timestamps[0] == slot.old_start)
            continue;
        slot.pending = false;
        found = true;
        // OptiScaler filters out possibly wrong measured high values as well
        const float milliseconds = float(double(timestamps[1] - timestamps[0]) * double(m_period) / 1e6);
        if (timestamps[1] > timestamps[0] && milliseconds < 100.0f)
            m_last = { slot.name, milliseconds };
    }
    return m_last;
}
} // namespace ns
