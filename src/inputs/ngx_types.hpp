#pragma once

// The part of NVIDIA's NGX ABI that games use, written down from observed behaviour and the public documentation. See
// "NGX" in docs/INJECTING.md.

#include <vulkan/vulkan.h>

#include <cstdint>

namespace ns::ngx
{
using Result = uint32_t;
constexpr Result Success = 0x1;
constexpr Result Fail = 0xBAD00000; // games test the upper 12 bits
constexpr Result FailFeatureNotSupported = Fail | 1;
constexpr Result FailFeatureNotFound = Fail | 4;
constexpr Result FailInvalidParameter = Fail | 5;
constexpr Result FailNotInitialized = Fail | 7;
constexpr Result FailUnableToInitializeFeature = Fail | 11;
constexpr Result FailUnsupportedParameter = Fail | 14;

inline bool failed(Result result) { return (result & 0xFFF00000) == Fail; }

constexpr int FeatureSuperSampling = 1, FeatureFrameGeneration = 11;
constexpr int SdkVersion = 0x15;

// DLSS.Feature.Create.Flags
enum CreateFlags : uint32_t
{
    IsHDR = 1 << 0,
    MVLowRes = 1 << 1,
    MVJittered = 1 << 2,
    DepthInverted = 1 << 3,
    DoSharpening = 1 << 5,
    AutoExposure = 1 << 6,
};

// DLSSG.*
using PfnLogCallback = void (*)(const char* message, int level, int feature);

// PerfQualityValue
enum class Quality : int { Performance, Balanced, Quality, UltraPerformance, UltraQuality, DLAA };

// Games and the NGX SDK call through the vtable, so the order of the functions is ABI: the one of the declarations, as
// the Itanium C++ ABI lays them out. No virtual destructor.
class Parameter
{
  public:
    virtual void Set(const char* name, unsigned long long value) = 0;
    virtual void Set(const char* name, float value) = 0;
    virtual void Set(const char* name, double value) = 0;
    virtual void Set(const char* name, unsigned int value) = 0;
    virtual void Set(const char* name, int value) = 0;
    virtual void SetD3D11(const char* name, void* value) = 0;
    virtual void SetD3D12(const char* name, void* value) = 0;
    virtual void Set(const char* name, void* value) = 0;

    virtual Result Get(const char* name, unsigned long long* value) const = 0;
    virtual Result Get(const char* name, float* value) const = 0;
    virtual Result Get(const char* name, double* value) const = 0;
    virtual Result Get(const char* name, unsigned int* value) const = 0;
    virtual Result Get(const char* name, int* value) const = 0;
    virtual Result GetD3D11(const char* name, void** value) const = 0;
    virtual Result GetD3D12(const char* name, void** value) const = 0;
    virtual Result Get(const char* name, void** value) const = 0;

    virtual void Reset() = 0;

  protected:
    ~Parameter() = default;
};

struct ImageViewInfo
{
    VkImageView view;
    VkImage image;
    VkImageSubresourceRange range;
    VkFormat format;
    uint32_t width, height; // of the image, not of the part in use
};

struct BufferInfo
{
    VkBuffer buffer;
    uint32_t size;
};

struct Resource
{
    union
    {
        ImageViewInfo image;
        BufferInfo buffer;
    };
    int type; // 0 image view, 1 buffer
    bool read_write;
};
static_assert(sizeof(ImageViewInfo) == 48 && sizeof(Resource) == 56);

struct Handle
{
    uint32_t id; // the driver's libraries have the feature behind it
};

struct FeatureDiscoveryInfo // the start of it
{
    int sdk_version;
    int feature;
};

constexpr int AdapterUnsupported = 4;
struct FeatureRequirement
{
    int unsupported; // 0 = supported
    uint32_t min_hardware_architecture;
    char min_os_version[255];
};
} // namespace ns::ngx
