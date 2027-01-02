#pragma once

#include <cstdint>
#include <string>

#include "anicli/fg/types.h"

namespace anicli::fg {

class VulkanContext {
public:
    VulkanContext() = default;
    ~VulkanContext();
    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;

    Status create(bool request_surface_extensions = true);
    void destroy();

    VkInstance instance() const { return instance_; }
    VkPhysicalDevice physicalDevice() const { return physical_device_; }
    VkDevice device() const { return device_; }
    VkQueue graphicsQueue() const { return graphics_queue_; }
    VkQueue computeQueue() const { return compute_queue_; }
    uint32_t graphicsFamily() const { return graphics_family_; }
    uint32_t computeFamily() const { return compute_family_; }
    VkCommandPool commandPool() const { return command_pool_; }
    VkPhysicalDeviceProperties properties() const { return properties_; }
    const DeviceCapabilities& capabilities() const { return caps_; }

    uint32_t findMemoryType(uint32_t type_bits, VkMemoryPropertyFlags properties) const;
    Status createImage(uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage,
                       VkMemoryPropertyFlags memory_properties, VkImage& image,
                       VkDeviceMemory& memory) const;
    void destroyImage(VkImage& image, VkDeviceMemory& memory) const;
    Status createHostBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& buffer,
                            VkDeviceMemory& memory) const;
    void destroyBuffer(VkBuffer& buffer, VkDeviceMemory& memory) const;
    Status createDeviceBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& buffer,
                              VkDeviceMemory& memory) const;

    VkCommandBuffer beginSingleTimeCommands() const;
    Status endSingleTimeCommands(VkCommandBuffer command_buffer) const;
    Status waitIdle() const;
    Status allocateCommandBuffers(uint32_t count, VkCommandBuffer* out) const;
    Status createFence(bool signaled, VkFence& fence) const;

    static Status mapVulkanResult(VkResult result);

private:
    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue graphics_queue_ = VK_NULL_HANDLE;
    VkQueue compute_queue_ = VK_NULL_HANDLE;
    uint32_t graphics_family_ = 0;
    uint32_t compute_family_ = 0;
    VkCommandPool command_pool_ = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties properties_{};
    DeviceCapabilities caps_{};
};

}  // namespace anicli::fg
