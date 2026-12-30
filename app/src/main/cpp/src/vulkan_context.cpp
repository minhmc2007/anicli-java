#include "anicli/fg/vulkan_context.h"

#include "anicli/fg/capabilities.h"

#include <cstring>
#include <vector>

namespace anicli::fg {

namespace {

bool extensionAvailable(const std::vector<VkExtensionProperties>& props, const char* name) {
    for (const auto& prop : props) {
        if (std::strcmp(prop.extensionName, name) == 0) {
            return true;
        }
    }
    return false;
}

}  // namespace

VulkanContext::~VulkanContext() { destroy(); }

Status VulkanContext::mapVulkanResult(VkResult result) {
    switch (result) {
        case VK_SUCCESS:
        case VK_SUBOPTIMAL_KHR:
            return Status::OK;
        case VK_ERROR_OUT_OF_HOST_MEMORY:
        case VK_ERROR_OUT_OF_DEVICE_MEMORY:
            return Status::ERR_OUT_OF_MEMORY;
        case VK_ERROR_DEVICE_LOST:
            return Status::ERR_DEVICE_LOST;
        default:
            return Status::ERR_VULKAN_UNAVAILABLE;
    }
}

void VulkanContext::destroy() {
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
        if (command_pool_ != VK_NULL_HANDLE) {
            vkDestroyCommandPool(device_, command_pool_, nullptr);
            command_pool_ = VK_NULL_HANDLE;
        }
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }
    if (instance_ != VK_NULL_HANDLE) {
        vkDestroyInstance(instance_, nullptr);
        instance_ = VK_NULL_HANDLE;
    }
}

Status VulkanContext::create(bool request_surface_extensions) {
    destroy();
    caps_ = DeviceCapabilities{};
    caps_ = probeCapabilities();

    if (caps_.queue_families.graphics < 0 || caps_.queue_families.compute < 0) {
        return Status::ERR_VULKAN_UNAVAILABLE;
    }

    uint32_t instance_version = VK_API_VERSION_1_0;
    auto enumerateVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
            vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
    if (enumerateVersion != nullptr) {
        uint32_t version = 0;
        if (enumerateVersion(&version) == VK_SUCCESS && version >= VK_API_VERSION_1_1) {
            instance_version = VK_API_VERSION_1_1;
        }
    }

    uint32_t ext_count = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, nullptr);
    std::vector<VkExtensionProperties> exts(ext_count);
    if (ext_count > 0) {
        vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, exts.data());
    }
    std::vector<const char*> enabled_exts;
    if (extensionAvailable(exts, VK_KHR_SURFACE_EXTENSION_NAME)) {
        enabled_exts.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
    }
    if (request_surface_extensions &&
        extensionAvailable(exts, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME)) {
        enabled_exts.push_back(VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);
    }

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "anicli_fg";
    app.applicationVersion = 1;
    app.pEngineName = "anicli_fg";
    app.engineVersion = 1;
    app.apiVersion = instance_version;

    VkInstanceCreateInfo instance_info{};
    instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instance_info.pApplicationInfo = &app;
    instance_info.enabledExtensionCount = static_cast<uint32_t>(enabled_exts.size());
    instance_info.ppEnabledExtensionNames = enabled_exts.empty() ? nullptr : enabled_exts.data();

    VkResult result = vkCreateInstance(&instance_info, nullptr, &instance_);
    if (result != VK_SUCCESS) {
        return mapVulkanResult(result);
    }

    uint32_t device_count = 0;
    vkEnumeratePhysicalDevices(instance_, &device_count, nullptr);
    if (device_count == 0) {
        return Status::ERR_VULKAN_UNAVAILABLE;
    }
    std::vector<VkPhysicalDevice> devices(device_count);
    vkEnumeratePhysicalDevices(instance_, &device_count, devices.data());
    physical_device_ = devices[0];
    vkGetPhysicalDeviceProperties(physical_device_, &properties_);

    uint32_t dev_ext_count = 0;
    vkEnumerateDeviceExtensionProperties(physical_device_, nullptr, &dev_ext_count, nullptr);
    std::vector<VkExtensionProperties> dev_exts(dev_ext_count);
    if (dev_ext_count > 0) {
        vkEnumerateDeviceExtensionProperties(physical_device_, nullptr, &dev_ext_count, dev_exts.data());
    }
    std::vector<const char*> device_extensions;
    if (extensionAvailable(dev_exts, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
        device_extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }
    if (extensionAvailable(dev_exts,
                           VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME)) {
        device_extensions.push_back(
                VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME);
    }
    if (properties_.apiVersion < VK_API_VERSION_1_1 &&
        extensionAvailable(dev_exts, VK_KHR_SAMPLER_YCBCR_CONVERSION_EXTENSION_NAME)) {
        device_extensions.push_back(VK_KHR_SAMPLER_YCBCR_CONVERSION_EXTENSION_NAME);
    }

    // Query and enable only features that the device advertises.
    VkPhysicalDeviceFeatures2 supported_features{};
    supported_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    VkPhysicalDeviceVulkan11Features supported_v11{};
    supported_v11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    VkPhysicalDeviceSamplerYcbcrConversionFeatures supported_ycbcr{};
    supported_ycbcr.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES;
    if (properties_.apiVersion >= VK_API_VERSION_1_1) {
        supported_features.pNext = &supported_v11;
    } else {
        supported_features.pNext = &supported_ycbcr;
    }
    auto getFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
            vkGetInstanceProcAddr(instance_, "vkGetPhysicalDeviceFeatures2"));
    if (getFeatures2 == nullptr) {
        getFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
                vkGetInstanceProcAddr(instance_, "vkGetPhysicalDeviceFeatures2KHR"));
    }
    if (getFeatures2 != nullptr) {
        getFeatures2(physical_device_, &supported_features);
    }

    VkPhysicalDeviceFeatures enabled_core{};
    enabled_core.shaderStorageImageExtendedFormats =
            supported_features.features.shaderStorageImageExtendedFormats;
    enabled_core.shaderStorageImageWriteWithoutFormat =
            supported_features.features.shaderStorageImageWriteWithoutFormat;

    VkPhysicalDeviceVulkan11Features enabled_v11{};
    enabled_v11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    enabled_v11.samplerYcbcrConversion =
            properties_.apiVersion >= VK_API_VERSION_1_1
                    ? supported_v11.samplerYcbcrConversion
                    : VK_FALSE;
    VkPhysicalDeviceSamplerYcbcrConversionFeatures enabled_ycbcr{};
    enabled_ycbcr.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES;
    enabled_ycbcr.samplerYcbcrConversion =
            properties_.apiVersion < VK_API_VERSION_1_1
                    ? supported_ycbcr.samplerYcbcrConversion
                    : VK_FALSE;

    VkPhysicalDeviceFeatures2 enabled_features{};
    enabled_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    enabled_features.features = enabled_core;
    if (properties_.apiVersion >= VK_API_VERSION_1_1) {
        enabled_features.pNext = &enabled_v11;
    } else if (extensionAvailable(dev_exts, VK_KHR_SAMPLER_YCBCR_CONVERSION_EXTENSION_NAME)) {
        enabled_features.pNext = &enabled_ycbcr;
    }

    uint32_t queue_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical_device_, &queue_count, nullptr);
    std::vector<VkQueueFamilyProperties> queue_props(queue_count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical_device_, &queue_count, queue_props.data());

    graphics_family_ = static_cast<uint32_t>(caps_.queue_families.graphics);
    compute_family_ = static_cast<uint32_t>(caps_.queue_families.compute);
    float priority = 1.0f;
    std::vector<VkDeviceQueueCreateInfo> queue_infos;
    VkDeviceQueueCreateInfo graphics_info{};
    graphics_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    graphics_info.queueFamilyIndex = graphics_family_;
    graphics_info.queueCount = 1;
    graphics_info.pQueuePriorities = &priority;
    queue_infos.push_back(graphics_info);
    if (compute_family_ != graphics_family_) {
        VkDeviceQueueCreateInfo compute_info{};
        compute_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        compute_info.queueFamilyIndex = compute_family_;
        compute_info.queueCount = 1;
        compute_info.pQueuePriorities = &priority;
        queue_infos.push_back(compute_info);
    }

    VkDeviceCreateInfo device_info{};
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.pNext = &enabled_features;
    device_info.queueCreateInfoCount = static_cast<uint32_t>(queue_infos.size());
    device_info.pQueueCreateInfos = queue_infos.data();
    device_info.enabledExtensionCount = static_cast<uint32_t>(device_extensions.size());
    device_info.ppEnabledExtensionNames =
            device_extensions.empty() ? nullptr : device_extensions.data();
    device_info.pEnabledFeatures = nullptr;

    result = vkCreateDevice(physical_device_, &device_info, nullptr, &device_);
    if (result != VK_SUCCESS) {
        return mapVulkanResult(result);
    }
    vkGetDeviceQueue(device_, graphics_family_, 0, &graphics_queue_);
    if (compute_family_ == graphics_family_) {
        compute_queue_ = graphics_queue_;
    } else {
        vkGetDeviceQueue(device_, compute_family_, 0, &compute_queue_);
    }

    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.queueFamilyIndex = graphics_family_;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    result = vkCreateCommandPool(device_, &pool_info, nullptr, &command_pool_);
    if (result != VK_SUCCESS) {
        return mapVulkanResult(result);
    }
    return Status::OK;
}

uint32_t VulkanContext::findMemoryType(uint32_t type_bits, VkMemoryPropertyFlags properties) const {
    VkPhysicalDeviceMemoryProperties memory_props{};
    vkGetPhysicalDeviceMemoryProperties(physical_device_, &memory_props);
    for (uint32_t i = 0; i < memory_props.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) != 0 &&
            (memory_props.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    return UINT32_MAX;
}

Status VulkanContext::createImage(uint32_t width, uint32_t height, VkFormat format,
                                  VkImageUsageFlags usage, VkMemoryPropertyFlags memory_properties,
                                  VkImage& image, VkDeviceMemory& memory) const {
    image = VK_NULL_HANDLE;
    memory = VK_NULL_HANDLE;
    VkImageCreateInfo image_info{};
    image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = format;
    image_info.extent = {width, height, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = usage;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkResult result = vkCreateImage(device_, &image_info, nullptr, &image);
    if (result != VK_SUCCESS) {
        return mapVulkanResult(result);
    }
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device_, image, &requirements);
    const uint32_t type_index = findMemoryType(requirements.memoryTypeBits, memory_properties);
    if (type_index == UINT32_MAX) {
        vkDestroyImage(device_, image, nullptr);
        image = VK_NULL_HANDLE;
        return Status::ERR_OUT_OF_MEMORY;
    }
    VkMemoryAllocateInfo allocate_info{};
    allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate_info.allocationSize = requirements.size;
    allocate_info.memoryTypeIndex = type_index;
    result = vkAllocateMemory(device_, &allocate_info, nullptr, &memory);
    if (result != VK_SUCCESS) {
        vkDestroyImage(device_, image, nullptr);
        image = VK_NULL_HANDLE;
        return mapVulkanResult(result);
    }
    result = vkBindImageMemory(device_, image, memory, 0);
    if (result != VK_SUCCESS) {
        vkFreeMemory(device_, memory, nullptr);
        vkDestroyImage(device_, image, nullptr);
        image = VK_NULL_HANDLE;
        memory = VK_NULL_HANDLE;
        return mapVulkanResult(result);
    }
    return Status::OK;
}

void VulkanContext::destroyImage(VkImage& image, VkDeviceMemory& memory) const {
    if (device_ != VK_NULL_HANDLE) {
        if (image != VK_NULL_HANDLE) {
            vkDestroyImage(device_, image, nullptr);
        }
        if (memory != VK_NULL_HANDLE) {
            vkFreeMemory(device_, memory, nullptr);
        }
    }
    image = VK_NULL_HANDLE;
    memory = VK_NULL_HANDLE;
}

Status VulkanContext::createHostBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                       VkBuffer& buffer, VkDeviceMemory& memory) const {
    return createDeviceBuffer(size, usage | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, buffer, memory);
}

Status VulkanContext::createDeviceBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                         VkBuffer& buffer, VkDeviceMemory& memory) const {
    buffer = VK_NULL_HANDLE;
    memory = VK_NULL_HANDLE;
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult result = vkCreateBuffer(device_, &info, nullptr, &buffer);
    if (result != VK_SUCCESS) {
        return mapVulkanResult(result);
    }
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device_, buffer, &requirements);
    VkMemoryPropertyFlags props = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                  VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type_index = findMemoryType(requirements.memoryTypeBits, props);
    if (type_index == UINT32_MAX) {
        props = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        type_index = findMemoryType(requirements.memoryTypeBits, props);
    }
    if (type_index == UINT32_MAX) {
        vkDestroyBuffer(device_, buffer, nullptr);
        buffer = VK_NULL_HANDLE;
        return Status::ERR_OUT_OF_MEMORY;
    }
    VkMemoryAllocateInfo allocate_info{};
    allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate_info.allocationSize = requirements.size;
    allocate_info.memoryTypeIndex = type_index;
    result = vkAllocateMemory(device_, &allocate_info, nullptr, &memory);
    if (result != VK_SUCCESS) {
        vkDestroyBuffer(device_, buffer, nullptr);
        buffer = VK_NULL_HANDLE;
        return mapVulkanResult(result);
    }
    result = vkBindBufferMemory(device_, buffer, memory, 0);
    if (result != VK_SUCCESS) {
        vkFreeMemory(device_, memory, nullptr);
        vkDestroyBuffer(device_, buffer, nullptr);
        buffer = VK_NULL_HANDLE;
        memory = VK_NULL_HANDLE;
        return mapVulkanResult(result);
    }
    return Status::OK;
}

void VulkanContext::destroyBuffer(VkBuffer& buffer, VkDeviceMemory& memory) const {
    if (device_ != VK_NULL_HANDLE) {
        if (buffer != VK_NULL_HANDLE) {
            vkDestroyBuffer(device_, buffer, nullptr);
        }
        if (memory != VK_NULL_HANDLE) {
            vkFreeMemory(device_, memory, nullptr);
        }
    }
    buffer = VK_NULL_HANDLE;
    memory = VK_NULL_HANDLE;
}

VkCommandBuffer VulkanContext::beginSingleTimeCommands() const {
    VkCommandBufferAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    info.commandPool = command_pool_;
    info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    info.commandBufferCount = 1;
    VkCommandBuffer command_buffer = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(device_, &info, &command_buffer) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(command_buffer, &begin) != VK_SUCCESS) {
        vkFreeCommandBuffers(device_, command_pool_, 1, &command_buffer);
        return VK_NULL_HANDLE;
    }
    return command_buffer;
}

Status VulkanContext::endSingleTimeCommands(VkCommandBuffer command_buffer) const {
    if (command_buffer == VK_NULL_HANDLE) {
        return Status::ERR_INVALID_STATE;
    }
    VkResult result = vkEndCommandBuffer(command_buffer);
    if (result != VK_SUCCESS) {
        vkFreeCommandBuffers(device_, command_pool_, 1, &command_buffer);
        return mapVulkanResult(result);
    }
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command_buffer;
    result = vkQueueSubmit(graphics_queue_, 1, &submit, VK_NULL_HANDLE);
    if (result == VK_SUCCESS) {
        result = vkQueueWaitIdle(graphics_queue_);
    }
    vkFreeCommandBuffers(device_, command_pool_, 1, &command_buffer);
    return mapVulkanResult(result);
}

Status VulkanContext::waitIdle() const {
    if (device_ == VK_NULL_HANDLE) {
        return Status::ERR_INVALID_STATE;
    }
    return mapVulkanResult(vkDeviceWaitIdle(device_));
}

Status VulkanContext::allocateCommandBuffers(uint32_t count, VkCommandBuffer* out) const {
    VkCommandBufferAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    info.commandPool = command_pool_;
    info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    info.commandBufferCount = count;
    return mapVulkanResult(vkAllocateCommandBuffers(device_, &info, out));
}

Status VulkanContext::createFence(bool signaled, VkFence& fence) const {
    VkFenceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    info.flags = signaled ? VK_FENCE_CREATE_SIGNALED_BIT : 0;
    return mapVulkanResult(vkCreateFence(device_, &info, nullptr, &fence));
}

}  // namespace anicli::fg
