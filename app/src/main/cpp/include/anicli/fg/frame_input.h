#pragma once

#include <cstdint>
#include <vector>

#include "anicli/fg/types.h"
#include "anicli/fg/vulkan_context.h"

namespace anicli::fg {

struct ImportedFrame {
    SourceImage image{};
    AHardwareBuffer* buffer = nullptr;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t width = 0;
    uint32_t height = 0;
    ColorSpace color_space = ColorSpace::Unknown;
    bool valid = false;
};

class HardwareBufferImporter {
public:
    Status initialize(VulkanContext* context);
    void shutdown();

    // Takes ownership of one caller-held AHardwareBuffer reference on both success and failure.
    Status import(AHardwareBuffer* buffer, uint32_t width, uint32_t height,
                  ColorSpace color_space, ImportedFrame& out);
    void release(ImportedFrame& frame);

    bool ycbcrSupported() const { return caps_.has_ycbcr_conversion; }

private:
    struct CachedSampler {
        VkFormat format = VK_FORMAT_UNDEFINED;
        uint64_t external_format = 0;
        bool needs_ycbcr = false;
        VkSamplerYcbcrModelConversion ycbcr_model =
                VK_SAMPLER_YCBCR_MODEL_CONVERSION_RGB_IDENTITY;
        VkSamplerYcbcrRange ycbcr_range = VK_SAMPLER_YCBCR_RANGE_ITU_FULL;
        VkComponentMapping components{};
        VkChromaLocation x_chroma_offset = VK_CHROMA_LOCATION_COSITED_EVEN;
        VkChromaLocation y_chroma_offset = VK_CHROMA_LOCATION_COSITED_EVEN;
        VkSamplerYcbcrConversion conversion = VK_NULL_HANDLE;
        VkSampler sampler = VK_NULL_HANDLE;
    };

    bool isYcbcrFormat(VkFormat format) const;

    VulkanContext* context_ = nullptr;
    VkDevice device_ = VK_NULL_HANDLE;
    DeviceCapabilities caps_{};
    std::vector<CachedSampler> cached_samplers_;
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID getAhbProperties_ = nullptr;
    PFN_vkCreateSamplerYcbcrConversion createYcbcrConversion_ = nullptr;
    PFN_vkDestroySamplerYcbcrConversion destroyYcbcrConversion_ = nullptr;
};

}  // namespace anicli::fg
