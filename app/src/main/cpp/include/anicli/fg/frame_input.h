#pragma once

#include "anicli/fg/types.h"
#include "anicli/fg/vulkan_context.h"

namespace anicli::fg {

struct ImportedFrame {
    SourceImage image{};
    AHardwareBuffer* buffer = nullptr;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkSamplerYcbcrConversion conversion = VK_NULL_HANDLE;
    uint32_t width = 0;
    uint32_t height = 0;
    ColorSpace color_space = ColorSpace::Unknown;
    bool valid = false;
    bool own_sampler = false;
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
    bool isYcbcrFormat(VkFormat format) const;

    VulkanContext* context_ = nullptr;
    VkDevice device_ = VK_NULL_HANDLE;
    DeviceCapabilities caps_{};
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID getAhbProperties_ = nullptr;
    PFN_vkCreateSamplerYcbcrConversion createYcbcrConversion_ = nullptr;
    PFN_vkDestroySamplerYcbcrConversion destroyYcbcrConversion_ = nullptr;
};

}  // namespace anicli::fg
