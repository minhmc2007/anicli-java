#include "anicli/fg/output_swapchain.h"

#include <algorithm>
#include <limits>

namespace anicli::fg {

OutputSwapchain::~OutputSwapchain() { shutdown(); }

Status OutputSwapchain::initialize(VulkanContext* context, ANativeWindow* window, uint32_t width,
                                   uint32_t height) {
    if (context == nullptr || window == nullptr) {
        return Status::BYPASS_GEOMETRY;
    }
    context_ = context;
    device_ = context->device();
    physical_ = context->physicalDevice();

    auto create_surface = reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(
            vkGetInstanceProcAddr(context->instance(), "vkCreateAndroidSurfaceKHR"));
    if (create_surface == nullptr) {
        return Status::ERR_VULKAN_UNAVAILABLE;
    }
    VkAndroidSurfaceCreateInfoKHR surface_info{};
    surface_info.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
    surface_info.window = window;
    VkResult result = create_surface(context->instance(), &surface_info, nullptr, &surface_);
    if (result != VK_SUCCESS) {
        return VulkanContext::mapVulkanResult(result);
    }

    VkBool32 present_supported = VK_FALSE;
    result = vkGetPhysicalDeviceSurfaceSupportKHR(physical_, context->graphicsFamily(), surface_,
                                                  &present_supported);
    if (result != VK_SUCCESS || present_supported != VK_TRUE) {
        return Status::ERR_VULKAN_UNAVAILABLE;
    }

    if (width == 0 || height == 0) {
        return Status::BYPASS_GEOMETRY;
    }

    Status status = context_->allocateCommandBuffers(1, &command_buffer_);
    if (status != Status::OK) {
        return status;
    }
    VkSemaphoreCreateInfo semaphore_info{};
    semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (vkCreateSemaphore(device_, &semaphore_info, nullptr, &image_available_) != VK_SUCCESS ||
        vkCreateSemaphore(device_, &semaphore_info, nullptr, &render_finished_) != VK_SUCCESS) {
        return Status::ERR_OUT_OF_MEMORY;
    }
    status = context_->createFence(false, fence_);
    if (status != Status::OK) {
        return status;
    }
    return createSwapchain(width, height);
}

void OutputSwapchain::destroySwapchain() {
    if (device_ == VK_NULL_HANDLE) {
        return;
    }
    if (swapchain_ != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
    images_.clear();
}

Status OutputSwapchain::createSwapchain(uint32_t width, uint32_t height) {
    VkSurfaceCapabilitiesKHR caps{};
    VkResult result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps);
    if (result != VK_SUCCESS) {
        return VulkanContext::mapVulkanResult(result);
    }
    // Use the explicit SurfaceView size from the caller. Android's
    // currentExtent reflects NATIVE_WINDOW_DEFAULT_WIDTH/HEIGHT, which is
    // only updated after a buffer is queued and can remain stale at the old
    // surface size immediately after a resize.
    width = std::clamp(width, caps.minImageExtent.width, caps.maxImageExtent.width);
    height = std::clamp(height, caps.minImageExtent.height, caps.maxImageExtent.height);
    width = std::max(width, 1u);
    height = std::max(height, 1u);

    uint32_t format_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &format_count, nullptr);
    if (format_count == 0) {
        return Status::ERR_VULKAN_UNAVAILABLE;
    }
    std::vector<VkSurfaceFormatKHR> formats(format_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &format_count, formats.data());
    VkSurfaceFormatKHR chosen = formats[0];
    const VkFormat preferred[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM,
                                  VK_FORMAT_R8G8B8A8_UNORM};
    bool found = false;
    for (VkFormat pref : preferred) {
        for (const auto& candidate : formats) {
            if (candidate.format == pref) {
                chosen = candidate;
                found = true;
                break;
            }
        }
        if (found) {
            break;
        }
    }

    uint32_t mode_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &mode_count, nullptr);
    std::vector<VkPresentModeKHR> modes(mode_count);
    if (mode_count > 0) {
        vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &mode_count, modes.data());
    }
    VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;
    for (VkPresentModeKHR mode : modes) {
        if (mode == VK_PRESENT_MODE_MAILBOX_KHR) {
            present_mode = mode;
            break;
        }
    }

    uint32_t image_count = std::max(caps.minImageCount + 1, 3u);
    if (caps.maxImageCount > 0) {
        image_count = std::min(image_count, caps.maxImageCount);
    }
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if ((caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0) {
        return Status::ERR_VULKAN_UNAVAILABLE;
    }

    VkSwapchainCreateInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    info.surface = surface_;
    info.minImageCount = image_count;
    info.imageFormat = chosen.format;
    info.imageColorSpace = chosen.colorSpace;
    info.imageExtent = {width, height};
    info.imageArrayLayers = 1;
    info.imageUsage = usage;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    // Contents are rendered in the surface's logical orientation. Matching
    // currentTransform makes Android rotate the buffer again by the display
    // rotation, so present identity and let the compositor handle rotation.
    info.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    info.presentMode = present_mode;
    info.clipped = VK_TRUE;
    info.oldSwapchain = VK_NULL_HANDLE;

    VkSwapchainKHR new_swapchain = VK_NULL_HANDLE;
    result = vkCreateSwapchainKHR(device_, &info, nullptr, &new_swapchain);
    if (result != VK_SUCCESS) {
        return VulkanContext::mapVulkanResult(result);
    }
    destroySwapchain();
    swapchain_ = new_swapchain;
    width_ = width;
    height_ = height;
    format_ = chosen.format;
    present_mode_ = present_mode;

    uint32_t count = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &count, nullptr);
    images_.resize(count);
    if (count > 0) {
        vkGetSwapchainImagesKHR(device_, swapchain_, &count, images_.data());
    }
    return Status::OK;
}

Status OutputSwapchain::recreate(uint32_t width, uint32_t height) {
    if (device_ == VK_NULL_HANDLE) {
        return Status::ERR_INVALID_STATE;
    }
    vkDeviceWaitIdle(device_);
    destroySwapchain();
    return createSwapchain(width, height);
}

Status OutputSwapchain::present(VkImage source_image, uint32_t source_width,
                                uint32_t source_height) {
    if (swapchain_ == VK_NULL_HANDLE || source_image == VK_NULL_HANDLE) {
        return Status::ERR_INVALID_STATE;
    }
    if (fence_submitted_) {
        VkResult wait = vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX);
        if (wait != VK_SUCCESS) {
            return VulkanContext::mapVulkanResult(wait);
        }
        vkResetFences(device_, 1, &fence_);
        fence_submitted_ = false;
    }

    uint32_t image_index = 0;
    VkResult result = vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX, image_available_,
                                            VK_NULL_HANDLE, &image_index);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        return Status::ERR_SURFACE_LOST;
    }
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        return VulkanContext::mapVulkanResult(result);
    }
    if (image_index >= images_.size()) {
        return Status::ERR_SURFACE_LOST;
    }

    vkResetCommandBuffer(command_buffer_, 0);
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    result = vkBeginCommandBuffer(command_buffer_, &begin);
    if (result != VK_SUCCESS) {
        return VulkanContext::mapVulkanResult(result);
    }

    VkImageMemoryBarrier src_barrier{};
    src_barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    src_barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    src_barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    src_barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    src_barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    src_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    src_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    src_barrier.image = source_image;
    src_barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &src_barrier);

    VkImageMemoryBarrier dst_barrier{};
    dst_barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    dst_barrier.srcAccessMask = 0;
    dst_barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    dst_barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    dst_barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    dst_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    dst_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    dst_barrier.image = images_[image_index];
    dst_barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &dst_barrier);

    VkClearColorValue black{};
    black.float32[3] = 1.0f;
    VkImageSubresourceRange clear_range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(command_buffer_, images_[image_index],
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &clear_range);
    VkImageMemoryBarrier clear_barrier{};
    clear_barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    clear_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    clear_barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    clear_barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    clear_barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    clear_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    clear_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    clear_barrier.image = images_[image_index];
    clear_barrier.subresourceRange = clear_range;
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &clear_barrier);

    int32_t dst_x0 = 0;
    int32_t dst_y0 = 0;
    int32_t dst_x1 = static_cast<int32_t>(width_);
    int32_t dst_y1 = static_cast<int32_t>(height_);
    if (static_cast<uint64_t>(source_width) * height_ >
        static_cast<uint64_t>(width_) * source_height) {
        uint32_t fit_height = static_cast<uint32_t>(
                static_cast<uint64_t>(width_) * source_height / source_width);
        fit_height = std::clamp(fit_height, 1u, height_);
        dst_y0 = static_cast<int32_t>((height_ - fit_height) / 2);
        dst_y1 = dst_y0 + static_cast<int32_t>(fit_height);
    } else if (static_cast<uint64_t>(source_width) * height_ <
               static_cast<uint64_t>(width_) * source_height) {
        uint32_t fit_width = static_cast<uint32_t>(
                static_cast<uint64_t>(height_) * source_width / source_height);
        fit_width = std::clamp(fit_width, 1u, width_);
        dst_x0 = static_cast<int32_t>((width_ - fit_width) / 2);
        dst_x1 = dst_x0 + static_cast<int32_t>(fit_width);
    }
    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[0] = {0, 0, 0};
    blit.srcOffsets[1] = {static_cast<int32_t>(source_width),
                          static_cast<int32_t>(source_height), 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[0] = {dst_x0, dst_y0, 0};
    blit.dstOffsets[1] = {dst_x1, dst_y1, 1};
    vkCmdBlitImage(command_buffer_, source_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   images_[image_index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                   VK_FILTER_LINEAR);

    VkImageMemoryBarrier present_barrier{};
    present_barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    present_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    present_barrier.dstAccessMask = 0;
    present_barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    present_barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    present_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    present_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    present_barrier.image = images_[image_index];
    present_barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &present_barrier);

    VkImageMemoryBarrier restore_barrier{};
    restore_barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    restore_barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    restore_barrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    restore_barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    restore_barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    restore_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    restore_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    restore_barrier.image = source_image;
    restore_barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(command_buffer_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &restore_barrier);

    result = vkEndCommandBuffer(command_buffer_);
    if (result != VK_SUCCESS) {
        return VulkanContext::mapVulkanResult(result);
    }

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &image_available_;
    submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command_buffer_;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &render_finished_;
    result = vkQueueSubmit(context_->graphicsQueue(), 1, &submit, fence_);
    if (result != VK_SUCCESS) {
        return VulkanContext::mapVulkanResult(result);
    }
    fence_submitted_ = true;

    VkPresentInfoKHR present{};
    present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &render_finished_;
    present.swapchainCount = 1;
    present.pSwapchains = &swapchain_;
    present.pImageIndices = &image_index;
    result = vkQueuePresentKHR(context_->graphicsQueue(), &present);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        return Status::ERR_SURFACE_LOST;
    }
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        return VulkanContext::mapVulkanResult(result);
    }
    return Status::OK;
}

void OutputSwapchain::shutdown() {
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
        if (fence_ != VK_NULL_HANDLE) {
            vkDestroyFence(device_, fence_, nullptr);
            fence_ = VK_NULL_HANDLE;
        }
        if (image_available_ != VK_NULL_HANDLE) {
            vkDestroySemaphore(device_, image_available_, nullptr);
            image_available_ = VK_NULL_HANDLE;
        }
        if (render_finished_ != VK_NULL_HANDLE) {
            vkDestroySemaphore(device_, render_finished_, nullptr);
            render_finished_ = VK_NULL_HANDLE;
        }
        if (command_buffer_ != VK_NULL_HANDLE && context_ != nullptr) {
            vkFreeCommandBuffers(device_, context_->commandPool(), 1, &command_buffer_);
            command_buffer_ = VK_NULL_HANDLE;
        }
        destroySwapchain();
        if (surface_ != VK_NULL_HANDLE) {
            vkDestroySurfaceKHR(context_->instance(), surface_, nullptr);
            surface_ = VK_NULL_HANDLE;
        }
    }
    context_ = nullptr;
    device_ = VK_NULL_HANDLE;
    physical_ = VK_NULL_HANDLE;
}

}  // namespace anicli::fg
