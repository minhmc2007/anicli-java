#include "anicli/fg/capabilities.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace anicli::fg {

namespace {

bool hasExtension(const std::vector<VkExtensionProperties>& props, const char* name) {
    for (const auto& prop : props) {
        if (std::strcmp(prop.extensionName, name) == 0) {
            return true;
        }
    }
    return false;
}

DeviceCapabilities queryUncached() {
    DeviceCapabilities caps{};

    uint32_t instance_version = VK_API_VERSION_1_0;
    auto enumerateVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
            vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
    if (enumerateVersion != nullptr) {
        uint32_t version = 0;
        if (enumerateVersion(&version) == VK_SUCCESS && version >= VK_API_VERSION_1_1) {
            instance_version = VK_API_VERSION_1_1;
        }
    }

    uint32_t instance_ext_count = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &instance_ext_count, nullptr);
    std::vector<VkExtensionProperties> instance_exts(instance_ext_count);
    if (instance_ext_count > 0) {
        vkEnumerateInstanceExtensionProperties(nullptr, &instance_ext_count, instance_exts.data());
    }
    const bool has_surface = hasExtension(instance_exts, VK_KHR_SURFACE_EXTENSION_NAME);
    const bool has_android_surface = hasExtension(instance_exts, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);

    std::vector<const char*> enabled_exts;
    if (has_surface) {
        enabled_exts.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
    }
    if (has_android_surface) {
        enabled_exts.push_back(VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);
    }

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "anicli_fg_probe";
    app.applicationVersion = 1;
    app.pEngineName = "anicli_fg";
    app.engineVersion = 1;
    app.apiVersion = instance_version;

    VkInstanceCreateInfo create_info{};
    create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create_info.pApplicationInfo = &app;
    create_info.enabledExtensionCount = static_cast<uint32_t>(enabled_exts.size());
    create_info.ppEnabledExtensionNames = enabled_exts.empty() ? nullptr : enabled_exts.data();

    VkInstance instance = VK_NULL_HANDLE;
    if (vkCreateInstance(&create_info, nullptr, &instance) != VK_SUCCESS) {
        return caps;
    }

    uint32_t device_count = 0;
    vkEnumeratePhysicalDevices(instance, &device_count, nullptr);
    if (device_count == 0) {
        vkDestroyInstance(instance, nullptr);
        return caps;
    }
    std::vector<VkPhysicalDevice> devices(device_count);
    vkEnumeratePhysicalDevices(instance, &device_count, devices.data());
    if (devices.empty()) {
        vkDestroyInstance(instance, nullptr);
        return caps;
    }

    // Prefer the first discrete/integrated GPU; on Android there is normally one.
    VkPhysicalDevice physical = devices[0];
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(physical, &props);
    caps.vulkan_api = props.apiVersion;
    std::snprintf(caps.device_name, sizeof(caps.device_name), "%s", props.deviceName);

    uint32_t dev_ext_count = 0;
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &dev_ext_count, nullptr);
    std::vector<VkExtensionProperties> dev_exts(dev_ext_count);
    if (dev_ext_count > 0) {
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &dev_ext_count, dev_exts.data());
    }
    caps.has_swapchain = hasExtension(dev_exts, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    caps.has_android_surface = has_android_surface;
    caps.has_ahardwarebuffer_import =
            hasExtension(dev_exts, VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME);

    auto getFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
            vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFeatures2"));
    if (getFeatures2 == nullptr) {
        getFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
                vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFeatures2KHR"));
    }
    bool sampler_ycbcr_supported = false;
    if (getFeatures2 != nullptr &&
        instance_version >= VK_API_VERSION_1_1 && props.apiVersion >= VK_API_VERSION_1_1) {
        VkPhysicalDeviceVulkan11Features features{};
        features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
        VkPhysicalDeviceFeatures2 features2{};
        features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features2.pNext = &features;
        getFeatures2(physical, &features2);
        sampler_ycbcr_supported = features.samplerYcbcrConversion == VK_TRUE;
    } else if (getFeatures2 != nullptr &&
               hasExtension(dev_exts, VK_KHR_SAMPLER_YCBCR_CONVERSION_EXTENSION_NAME)) {
        VkPhysicalDeviceSamplerYcbcrConversionFeatures ycbcr{};
        ycbcr.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES;
        VkPhysicalDeviceFeatures2 features2{};
        features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features2.pNext = &ycbcr;
        getFeatures2(physical, &features2);
        sampler_ycbcr_supported = ycbcr.samplerYcbcrConversion == VK_TRUE;
    }
    caps.has_ycbcr_conversion = sampler_ycbcr_supported;

    uint32_t queue_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &queue_count, nullptr);
    std::vector<VkQueueFamilyProperties> queues(queue_count);
    if (queue_count > 0) {
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &queue_count, queues.data());
    }
    for (uint32_t i = 0; i < queue_count; ++i) {
        const VkQueueFlags flags = queues[i].queueFlags;
        if ((flags & VK_QUEUE_GRAPHICS_BIT) != 0 && (flags & VK_QUEUE_COMPUTE_BIT) != 0) {
            caps.queue_families.graphics = static_cast<int>(i);
            caps.queue_families.compute = static_cast<int>(i);
            break;
        }
    }
    if (caps.queue_families.graphics < 0) {
        for (uint32_t i = 0; i < queue_count; ++i) {
            if ((queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0) {
                caps.queue_families.graphics = static_cast<int>(i);
                break;
            }
        }
        for (uint32_t i = 0; i < queue_count; ++i) {
            if ((queues[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0) {
                caps.queue_families.compute = static_cast<int>(i);
                break;
            }
        }
    }
    caps.queue_families.present = caps.queue_families.graphics;

    const VkFormat candidates[] = {
            VK_FORMAT_B8G8R8A8_UNORM,
            VK_FORMAT_R8G8B8A8_UNORM,
            VK_FORMAT_R8G8B8A8_UNORM,
    };
    for (VkFormat candidate : candidates) {
        VkFormatProperties format_props{};
        vkGetPhysicalDeviceFormatProperties(physical, candidate, &format_props);
        if ((format_props.optimalTilingFeatures &
             (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT)) != 0) {
            caps.swapchain_format = candidate;
            break;
        }
    }
    if (caps.swapchain_format == VK_FORMAT_UNDEFINED) {
        caps.swapchain_format = VK_FORMAT_B8G8R8A8_UNORM;
    }

    caps.supported = caps.has_swapchain && caps.has_android_surface &&
                     caps.has_ahardwarebuffer_import && caps.has_ycbcr_conversion &&
                     caps.queue_families.graphics >= 0 && caps.queue_families.compute >= 0 &&
                     caps.queue_families.present >= 0;

    vkDestroyInstance(instance, nullptr);
    return caps;
}

}  // namespace

DeviceCapabilities probeCapabilities(bool refresh) {
    static std::mutex mutex;
    static DeviceCapabilities cached;
    static bool initialized = false;
    std::lock_guard<std::mutex> lock(mutex);
    if (!initialized || refresh) {
        cached = queryUncached();
        initialized = true;
    }
    return cached;
}

std::string capabilitiesSummary(const DeviceCapabilities& caps) {
    char buffer[512];
    std::snprintf(buffer, sizeof(buffer),
                  "vulkan=0x%x;device=%s;swapchain=%d;android_surface=%d;ahb_import=%d;"
                  "ycbcr=%d;graphics=%d;compute=%d;present=%d;format=%d;supported=%d",
                  caps.vulkan_api, caps.device_name, caps.has_swapchain ? 1 : 0,
                  caps.has_android_surface ? 1 : 0, caps.has_ahardwarebuffer_import ? 1 : 0,
                  caps.has_ycbcr_conversion ? 1 : 0, caps.queue_families.graphics,
                  caps.queue_families.compute, caps.queue_families.present,
                  static_cast<int>(caps.swapchain_format), caps.supported ? 1 : 0);
    return std::string(buffer);
}

}  // namespace anicli::fg
