#pragma once

#include <cstdint>
#include <vector>

#include "anicli/fg/types.h"
#include "anicli/fg/vulkan_context.h"

namespace anicli::fg {

class OutputSwapchain {
public:
    OutputSwapchain() = default;
    ~OutputSwapchain();

    Status initialize(VulkanContext* context, ANativeWindow* window, uint32_t width,
                      uint32_t height);
    Status recreate(uint32_t width, uint32_t height);
    Status present(VkImage source_image, uint32_t source_width, uint32_t source_height);
    void shutdown();

    bool ready() const { return swapchain_ != VK_NULL_HANDLE; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    VkFormat format() const { return format_; }

private:
    Status createSwapchain(uint32_t width, uint32_t height);
    void destroySwapchain();

    VulkanContext* context_ = nullptr;
    VkDevice device_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    VkFormat format_ = VK_FORMAT_B8G8R8A8_UNORM;
    VkPresentModeKHR present_mode_ = VK_PRESENT_MODE_FIFO_KHR;
    std::vector<VkImage> images_;
    VkCommandBuffer command_buffer_ = VK_NULL_HANDLE;
    VkSemaphore image_available_ = VK_NULL_HANDLE;
    VkSemaphore render_finished_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    bool fence_submitted_ = false;
};

}  // namespace anicli::fg
