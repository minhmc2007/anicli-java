#include "anicli/fg/frame_input.h"

#include <cstring>

#if defined(__ANDROID__)
#include <android/hardware_buffer.h>
#endif

namespace anicli::fg {

Status HardwareBufferImporter::initialize(VulkanContext* context) {
    if (context == nullptr) {
        return Status::ERR_INVALID_ARGUMENT;
    }
    context_ = context;
    device_ = context->device();
    caps_ = context->capabilities();
    getAhbProperties_ = reinterpret_cast<PFN_vkGetAndroidHardwareBufferPropertiesANDROID>(
            vkGetDeviceProcAddr(device_, "vkGetAndroidHardwareBufferPropertiesANDROID"));
    createYcbcrConversion_ = reinterpret_cast<PFN_vkCreateSamplerYcbcrConversion>(
            vkGetDeviceProcAddr(device_, "vkCreateSamplerYcbcrConversion"));
    if (createYcbcrConversion_ == nullptr) {
        createYcbcrConversion_ = reinterpret_cast<PFN_vkCreateSamplerYcbcrConversion>(
                vkGetDeviceProcAddr(device_, "vkCreateSamplerYcbcrConversionKHR"));
    }
    destroyYcbcrConversion_ = reinterpret_cast<PFN_vkDestroySamplerYcbcrConversion>(
            vkGetDeviceProcAddr(device_, "vkDestroySamplerYcbcrConversion"));
    if (destroyYcbcrConversion_ == nullptr) {
        destroyYcbcrConversion_ = reinterpret_cast<PFN_vkDestroySamplerYcbcrConversion>(
                vkGetDeviceProcAddr(device_, "vkDestroySamplerYcbcrConversionKHR"));
    }
    if (getAhbProperties_ == nullptr || !caps_.has_ahardwarebuffer_import) {
        return Status::BYPASS_UNSUPPORTED_FORMAT;
    }
    return Status::OK;
}

void HardwareBufferImporter::shutdown() {
    if (device_ != VK_NULL_HANDLE) {
        for (auto& entry : cached_samplers_) {
            if (entry.sampler != VK_NULL_HANDLE) {
                vkDestroySampler(device_, entry.sampler, nullptr);
            }
            if (entry.conversion != VK_NULL_HANDLE && destroyYcbcrConversion_ != nullptr) {
                destroyYcbcrConversion_(device_, entry.conversion, nullptr);
            }
        }
    }
    cached_samplers_.clear();
    context_ = nullptr;
    device_ = VK_NULL_HANDLE;
    getAhbProperties_ = nullptr;
    createYcbcrConversion_ = nullptr;
    destroyYcbcrConversion_ = nullptr;
}

bool HardwareBufferImporter::isYcbcrFormat(VkFormat format) const {
    switch (format) {
        case VK_FORMAT_G8_B8_R8_3PLANE_420_UNORM:
        case VK_FORMAT_G8_B8_R8_3PLANE_422_UNORM:
        case VK_FORMAT_G8_B8_R8_3PLANE_444_UNORM:
        case VK_FORMAT_G8_B8R8_2PLANE_420_UNORM:
        case VK_FORMAT_G8_B8R8_2PLANE_422_UNORM:
        case VK_FORMAT_G8_B8R8_2PLANE_444_UNORM:
        case VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16:
        case VK_FORMAT_G10X6_B10X6R10X6_2PLANE_422_UNORM_3PACK16:
        case VK_FORMAT_G10X6_B10X6R10X6_2PLANE_444_UNORM_3PACK16:
        case VK_FORMAT_G12X4_B12X4R12X4_2PLANE_420_UNORM_3PACK16:
        case VK_FORMAT_G16_B16R16_2PLANE_420_UNORM:
        case VK_FORMAT_G16_B16R16_2PLANE_422_UNORM:
        case VK_FORMAT_G16_B16R16_2PLANE_444_UNORM:
            return true;
        default:
            return false;
    }
}

Status HardwareBufferImporter::import(AHardwareBuffer* buffer, uint32_t width, uint32_t height,
                                      ColorSpace color_space, ImportedFrame& out) {
    out = ImportedFrame{};
    if (device_ == VK_NULL_HANDLE || buffer == nullptr) {
        if (buffer != nullptr) {
            AHardwareBuffer_release(buffer);
        }
        return Status::ERR_INVALID_ARGUMENT;
    }

    AHardwareBuffer_Desc desc{};
    AHardwareBuffer_describe(buffer, &desc);
    if (width == 0) {
        width = desc.width;
    }
    if (height == 0) {
        height = desc.height;
    }
    if (width == 0 || height == 0) {
        AHardwareBuffer_release(buffer);
        return Status::BYPASS_GEOMETRY;
    }

    VkAndroidHardwareBufferFormatPropertiesANDROID format_props{};
    format_props.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID;
    VkAndroidHardwareBufferPropertiesANDROID ahb_props{};
    ahb_props.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID;
    ahb_props.pNext = &format_props;
    VkResult result = getAhbProperties_(device_, buffer, &ahb_props);
    if (result != VK_SUCCESS) {
        AHardwareBuffer_release(buffer);
        return Status::BYPASS_UNSUPPORTED_FORMAT;
    }

    const bool use_external_format = format_props.format == VK_FORMAT_UNDEFINED;
    const bool needs_ycbcr = use_external_format || isYcbcrFormat(format_props.format) ||
                             format_props.suggestedYcbcrModel !=
                                     VK_SAMPLER_YCBCR_MODEL_CONVERSION_RGB_IDENTITY;
    if (needs_ycbcr && (!caps_.has_ycbcr_conversion || createYcbcrConversion_ == nullptr ||
                        destroyYcbcrConversion_ == nullptr)) {
        AHardwareBuffer_release(buffer);
        return Status::BYPASS_UNSUPPORTED_FORMAT;
    }

    const VkFormat image_format = use_external_format ? VK_FORMAT_UNDEFINED : format_props.format;
    CachedSampler* cached = nullptr;
    for (auto& candidate : cached_samplers_) {
        if (candidate.format != image_format || candidate.needs_ycbcr != needs_ycbcr) {
            continue;
        }
        if (needs_ycbcr) {
            const VkComponentMapping& a = candidate.components;
            const VkComponentMapping& b = format_props.samplerYcbcrConversionComponents;
            if (candidate.external_format != format_props.externalFormat ||
                candidate.ycbcr_model != format_props.suggestedYcbcrModel ||
                candidate.ycbcr_range != format_props.suggestedYcbcrRange ||
                candidate.x_chroma_offset != format_props.suggestedXChromaOffset ||
                candidate.y_chroma_offset != format_props.suggestedYChromaOffset ||
                a.r != b.r || a.g != b.g || a.b != b.b || a.a != b.a) {
                continue;
            }
        } else if (candidate.external_format != 0) {
            continue;
        }
        cached = &candidate;
        break;
    }
    if (cached == nullptr) {
        CachedSampler entry{};
        entry.format = image_format;
        entry.external_format = needs_ycbcr ? format_props.externalFormat : 0;
        entry.needs_ycbcr = needs_ycbcr;
        VkSamplerYcbcrConversionInfo conversion_info{};
        if (needs_ycbcr) {
            entry.ycbcr_model = format_props.suggestedYcbcrModel;
            entry.ycbcr_range = format_props.suggestedYcbcrRange;
            entry.components = format_props.samplerYcbcrConversionComponents;
            entry.x_chroma_offset = format_props.suggestedXChromaOffset;
            entry.y_chroma_offset = format_props.suggestedYChromaOffset;
            VkExternalFormatANDROID conversion_external{};
            conversion_external.sType = VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID;
            conversion_external.externalFormat = format_props.externalFormat;
            VkSamplerYcbcrConversionCreateInfo conversion_create{};
            conversion_create.sType = VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_CREATE_INFO;
            conversion_create.pNext = use_external_format ? &conversion_external : nullptr;
            conversion_create.format = image_format;
            conversion_create.ycbcrModel = entry.ycbcr_model;
            conversion_create.ycbcrRange = entry.ycbcr_range;
            conversion_create.components = entry.components;
            conversion_create.xChromaOffset = entry.x_chroma_offset;
            conversion_create.yChromaOffset = entry.y_chroma_offset;
            conversion_create.chromaFilter = VK_FILTER_LINEAR;
            conversion_create.forceExplicitReconstruction = VK_FALSE;
            result = createYcbcrConversion_(device_, &conversion_create, nullptr,
                                            &entry.conversion);
            if (result != VK_SUCCESS) {
                AHardwareBuffer_release(buffer);
                return Status::BYPASS_UNSUPPORTED_FORMAT;
            }
            conversion_info.sType = VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO;
            conversion_info.conversion = entry.conversion;
        }

        VkSamplerCreateInfo sampler_info{};
        sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sampler_info.pNext = needs_ycbcr ? &conversion_info : nullptr;
        sampler_info.magFilter = VK_FILTER_LINEAR;
        sampler_info.minFilter = VK_FILTER_LINEAR;
        sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sampler_info.anisotropyEnable = VK_FALSE;
        sampler_info.maxAnisotropy = 1.0f;
        sampler_info.compareEnable = VK_FALSE;
        sampler_info.compareOp = VK_COMPARE_OP_ALWAYS;
        sampler_info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        sampler_info.unnormalizedCoordinates = VK_FALSE;
        result = vkCreateSampler(device_, &sampler_info, nullptr, &entry.sampler);
        if (result != VK_SUCCESS) {
            if (entry.conversion != VK_NULL_HANDLE) {
                destroyYcbcrConversion_(device_, entry.conversion, nullptr);
            }
            AHardwareBuffer_release(buffer);
            return Status::ERR_OUT_OF_MEMORY;
        }
        cached_samplers_.push_back(entry);
        cached = &cached_samplers_.back();
    }

    VkExternalMemoryImageCreateInfo external_memory{};
    external_memory.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    external_memory.handleTypes =
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
    VkExternalFormatANDROID external_format{};
    external_format.sType = VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID;
    external_format.externalFormat = format_props.externalFormat;
    VkImageCreateInfo image_info{};
    image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image_info.pNext = &external_memory;
    if (use_external_format) {
        external_memory.pNext = &external_format;
    }
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = image_format;
    image_info.extent = {width, height, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage image = VK_NULL_HANDLE;
    result = vkCreateImage(device_, &image_info, nullptr, &image);
    if (result != VK_SUCCESS) {
        AHardwareBuffer_release(buffer);
        return Status::BYPASS_UNSUPPORTED_FORMAT;
    }

    VkImportAndroidHardwareBufferInfoANDROID import_info{};
    import_info.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID;
    import_info.buffer = buffer;
    VkMemoryDedicatedAllocateInfo dedicated{};
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedicated.image = image;
    import_info.pNext = &dedicated;
    VkMemoryAllocateInfo alloc_info{};
    alloc_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc_info.pNext = &import_info;
    alloc_info.allocationSize = ahb_props.allocationSize;
    const uint32_t memory_type = context_->findMemoryType(
            ahb_props.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    alloc_info.memoryTypeIndex = memory_type;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (memory_type == UINT32_MAX ||
        vkAllocateMemory(device_, &alloc_info, nullptr, &memory) != VK_SUCCESS) {
        vkDestroyImage(device_, image, nullptr);
        AHardwareBuffer_release(buffer);
        return Status::ERR_OUT_OF_MEMORY;
    }
    result = vkBindImageMemory(device_, image, memory, 0);
    if (result != VK_SUCCESS) {
        vkFreeMemory(device_, memory, nullptr);
        vkDestroyImage(device_, image, nullptr);
        AHardwareBuffer_release(buffer);
        return Status::ERR_OUT_OF_MEMORY;
    }

    VkSamplerYcbcrConversionInfo view_conversion_info{};
    view_conversion_info.sType = VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO;
    view_conversion_info.conversion = needs_ycbcr ? cached->conversion : VK_NULL_HANDLE;
    VkImageViewCreateInfo view_info{};
    view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view_info.pNext = needs_ycbcr ? &view_conversion_info : nullptr;
    view_info.image = image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = image_format;
    view_info.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                            VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
    view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    view_info.subresourceRange.baseMipLevel = 0;
    view_info.subresourceRange.levelCount = 1;
    view_info.subresourceRange.baseArrayLayer = 0;
    view_info.subresourceRange.layerCount = 1;
    VkImageView view = VK_NULL_HANDLE;
    result = vkCreateImageView(device_, &view_info, nullptr, &view);
    if (result != VK_SUCCESS) {
        vkFreeMemory(device_, memory, nullptr);
        vkDestroyImage(device_, image, nullptr);
        AHardwareBuffer_release(buffer);
        return Status::BYPASS_UNSUPPORTED_FORMAT;
    }

    // Transition the imported decoder image once to GENERAL for direct sampling in compute.
    VkCommandBuffer command_buffer = context_->beginSingleTimeCommands();
    if (command_buffer == VK_NULL_HANDLE) {
        vkDestroyImageView(device_, view, nullptr);
        vkFreeMemory(device_, memory, nullptr);
        vkDestroyImage(device_, image, nullptr);
        AHardwareBuffer_release(buffer);
        return Status::ERR_INVALID_STATE;
    }
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = 0;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.baseMipLevel = 0;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(command_buffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &barrier);
    Status status = context_->endSingleTimeCommands(command_buffer);
    if (status != Status::OK) {
        vkDestroyImageView(device_, view, nullptr);
        vkFreeMemory(device_, memory, nullptr);
        vkDestroyImage(device_, image, nullptr);
        AHardwareBuffer_release(buffer);
        return status;
    }

    out.image.width = width;
    out.image.height = height;
    out.image.image = image;
    out.image.view = view;
    out.image.layout = VK_IMAGE_LAYOUT_GENERAL;
    out.image.format = image_info.format;
    out.image.sampler = cached->sampler;
    out.image.color_space = color_space;
    out.buffer = buffer;
    out.memory = memory;
    out.width = width;
    out.height = height;
    out.color_space = color_space;
    out.valid = true;
    return Status::OK;
}

void HardwareBufferImporter::release(ImportedFrame& frame) {
    if (device_ != VK_NULL_HANDLE) {
        if (frame.image.view != VK_NULL_HANDLE) {
            vkDestroyImageView(device_, frame.image.view, nullptr);
        }
        if (frame.image.image != VK_NULL_HANDLE) {
            vkDestroyImage(device_, frame.image.image, nullptr);
        }
        if (frame.memory != VK_NULL_HANDLE) {
            vkFreeMemory(device_, frame.memory, nullptr);
        }
    }
#if defined(__ANDROID__)
    if (frame.buffer != nullptr) {
        AHardwareBuffer_release(frame.buffer);
    }
#endif
    frame = ImportedFrame{};
}

}  // namespace anicli::fg
