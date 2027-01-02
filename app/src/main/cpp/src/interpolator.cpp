#include "anicli/fg/interpolator.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "shaders_embedded.h"

namespace anicli::fg {

namespace {

struct PushConstants {
    int32_t size[2];
    int32_t pad0[2];
    float rect[4];
    float timestep;
    float confidenceThreshold;
    float maxSearchRange;
    int32_t flags;
    float rotation;
    float pixelAspect;
    int32_t pad1[2];
};
static_assert(sizeof(PushConstants) == 64, "shader push constant size mismatch");

struct SimpleBarrier {
    VkImageMemoryBarrier barrier{};
};

void imageBarrier(VkCommandBuffer cmd, VkImage image, VkImageLayout old_layout,
                  VkImageLayout new_layout, VkAccessFlags src_access,
                  VkAccessFlags dst_access, VkPipelineStageFlags src_stage,
                  VkPipelineStageFlags dst_stage) {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = src_access;
    barrier.dstAccessMask = dst_access;
    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1,
                         &barrier);
}

}  // namespace

struct VulkanFrameInterpolator::Impl {
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        uint32_t width = 0;
        uint32_t height = 0;
    };

    struct Pipeline {
        VkDescriptorSetLayout layout = VK_NULL_HANDLE;
        VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkDescriptorSet set_alt = VK_NULL_HANDLE;
    };

    VulkanContext* context = nullptr;
    VkDevice device = VK_NULL_HANDLE;
    VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
    VkSampler linear_sampler = VK_NULL_HANDLE;
    VkSampler source_sampler = VK_NULL_HANDLE;
    VkCommandBuffer command_buffer = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    bool fence_pending = false;

    Pipeline preprocess;
    Pipeline classify;
    Pipeline global_motion;
    Pipeline tile_match;
    Pipeline flow_refine;
    Pipeline flow_confidence;
    Pipeline synthesize;

    Image luma_prev;
    Image luma_next;
    Image edge_prev;
    Image edge_next;
    Image flow_temp;
    Image flow_forward;
    Image flow_backward;
    Image confidence;
    Image occlusion;
    Image output;

    VkBuffer stats_buffer = VK_NULL_HANDLE;
    VkDeviceMemory stats_memory = VK_NULL_HANDLE;
    GpuPairStats* stats_mapped = nullptr;
    VkBuffer motion_buffer = VK_NULL_HANDLE;
    VkDeviceMemory motion_memory = VK_NULL_HANDLE;
    float* motion_mapped = nullptr;

    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t motion_width = 0;
    uint32_t motion_height = 0;
    float confidence_threshold = 0.42f;
    float max_search_range = 32.0f;
    bool configured = false;

    void destroyImage(Image& img) {
        if (device != VK_NULL_HANDLE) {
            if (img.view != VK_NULL_HANDLE) {
                vkDestroyImageView(device, img.view, nullptr);
            }
            if (img.image != VK_NULL_HANDLE) {
                vkDestroyImage(device, img.image, nullptr);
            }
            if (img.memory != VK_NULL_HANDLE) {
                vkFreeMemory(device, img.memory, nullptr);
            }
        }
        img = Image{};
    }

    void destroyPipeline(Pipeline& p) {
        if (device != VK_NULL_HANDLE) {
            if (p.pipeline != VK_NULL_HANDLE) {
                vkDestroyPipeline(device, p.pipeline, nullptr);
            }
            if (descriptor_pool != VK_NULL_HANDLE) {
                VkDescriptorSet sets[2]{};
                uint32_t count = 0;
                if (p.set != VK_NULL_HANDLE) {
                    sets[count++] = p.set;
                }
                if (p.set_alt != VK_NULL_HANDLE) {
                    sets[count++] = p.set_alt;
                }
                if (count > 0) {
                    vkFreeDescriptorSets(device, descriptor_pool, count, sets);
                }
            }
            if (p.pipeline_layout != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(device, p.pipeline_layout, nullptr);
            }
            if (p.layout != VK_NULL_HANDLE) {
                vkDestroyDescriptorSetLayout(device, p.layout, nullptr);
            }
        }
        p = Pipeline{};
    }

    void destroyAll() {
        if (device != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(device);
            if (stats_mapped != nullptr && stats_memory != VK_NULL_HANDLE) {
                vkUnmapMemory(device, stats_memory);
                stats_mapped = nullptr;
            }
            if (motion_mapped != nullptr && motion_memory != VK_NULL_HANDLE) {
                vkUnmapMemory(device, motion_memory);
                motion_mapped = nullptr;
            }
            if (stats_buffer != VK_NULL_HANDLE) {
                vkDestroyBuffer(device, stats_buffer, nullptr);
                stats_buffer = VK_NULL_HANDLE;
            }
            if (stats_memory != VK_NULL_HANDLE) {
                vkFreeMemory(device, stats_memory, nullptr);
                stats_memory = VK_NULL_HANDLE;
            }
            if (motion_buffer != VK_NULL_HANDLE) {
                vkDestroyBuffer(device, motion_buffer, nullptr);
                motion_buffer = VK_NULL_HANDLE;
            }
            if (motion_memory != VK_NULL_HANDLE) {
                vkFreeMemory(device, motion_memory, nullptr);
                motion_memory = VK_NULL_HANDLE;
            }
            destroyImage(luma_prev);
            destroyImage(luma_next);
            destroyImage(edge_prev);
            destroyImage(edge_next);
            destroyImage(flow_temp);
            destroyImage(flow_forward);
            destroyImage(flow_backward);
            destroyImage(confidence);
            destroyImage(occlusion);
            destroyImage(output);
            destroyPipeline(preprocess);
            destroyPipeline(classify);
            destroyPipeline(global_motion);
            destroyPipeline(tile_match);
            destroyPipeline(flow_refine);
            destroyPipeline(flow_confidence);
            destroyPipeline(synthesize);
            if (descriptor_pool != VK_NULL_HANDLE) {
                vkDestroyDescriptorPool(device, descriptor_pool, nullptr);
                descriptor_pool = VK_NULL_HANDLE;
            }
            if (linear_sampler != VK_NULL_HANDLE) {
                vkDestroySampler(device, linear_sampler, nullptr);
                linear_sampler = VK_NULL_HANDLE;
            }
            source_sampler = VK_NULL_HANDLE;
            if (fence != VK_NULL_HANDLE) {
                vkDestroyFence(device, fence, nullptr);
                fence = VK_NULL_HANDLE;
            }
            if (command_buffer != VK_NULL_HANDLE && context != nullptr) {
                vkFreeCommandBuffers(device, context->commandPool(), 1, &command_buffer);
                command_buffer = VK_NULL_HANDLE;
            }
        }
        fence_pending = false;
        configured = false;
    }

    Status createInternalImage(uint32_t w, uint32_t h, VkFormat format,
                               VkImageUsageFlags usage, Image& out) {
        out = Image{};
        out.width = w;
        out.height = h;
        out.format = format;
        Status status = context->createImage(w, h, format, usage,
                                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, out.image,
                                             out.memory);
        if (status != Status::OK) {
            return status;
        }
        VkImageViewCreateInfo view_info{};
        view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view_info.image = out.image;
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = format;
        view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkResult result = vkCreateImageView(device, &view_info, nullptr, &out.view);
        if (result != VK_SUCCESS) {
            destroyImage(out);
            return VulkanContext::mapVulkanResult(result);
        }
        // Initialize and move to GENERAL layout.
        VkCommandBuffer cmd = context->beginSingleTimeCommands();
        if (cmd == VK_NULL_HANDLE) {
            destroyImage(out);
            return Status::ERR_INVALID_STATE;
        }
        VkClearColorValue clear{};
        clear.float32[0] = 0.0f;
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        imageBarrier(cmd, out.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0,
                     VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                     VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT);
        if ((usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0) {
            vkCmdClearColorImage(cmd, out.image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &range);
        }
        status = context->endSingleTimeCommands(cmd);
        if (status != Status::OK) {
            destroyImage(out);
        }
        return status;
    }

    Status createPipeline(Pipeline& p, const char* shader_name,
                          const std::vector<VkDescriptorSetLayoutBinding>& bindings) {
        shaders::Spirv spirv{};
        if (!shaders::getShader(shader_name, spirv)) {
            return Status::ERR_INVALID_STATE;
        }
        VkShaderModuleCreateInfo module_info{};
        module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        module_info.codeSize = spirv.word_count * sizeof(uint32_t);
        module_info.pCode = spirv.words;
        VkShaderModule module = VK_NULL_HANDLE;
        VkResult result = vkCreateShaderModule(device, &module_info, nullptr, &module);
        if (result != VK_SUCCESS) {
            return VulkanContext::mapVulkanResult(result);
        }

        VkDescriptorSetLayoutCreateInfo layout_info{};
        layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layout_info.bindingCount = static_cast<uint32_t>(bindings.size());
        layout_info.pBindings = bindings.data();
        result = vkCreateDescriptorSetLayout(device, &layout_info, nullptr, &p.layout);
        if (result != VK_SUCCESS) {
            vkDestroyShaderModule(device, module, nullptr);
            return VulkanContext::mapVulkanResult(result);
        }

        VkPushConstantRange push_range{};
        push_range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        push_range.offset = 0;
        push_range.size = sizeof(PushConstants);
        VkPipelineLayoutCreateInfo pipeline_layout_info{};
        pipeline_layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pipeline_layout_info.setLayoutCount = 1;
        pipeline_layout_info.pSetLayouts = &p.layout;
        pipeline_layout_info.pushConstantRangeCount = 1;
        pipeline_layout_info.pPushConstantRanges = &push_range;
        result = vkCreatePipelineLayout(device, &pipeline_layout_info, nullptr,
                                        &p.pipeline_layout);
        if (result != VK_SUCCESS) {
            vkDestroyShaderModule(device, module, nullptr);
            destroyPipeline(p);
            return VulkanContext::mapVulkanResult(result);
        }

        VkComputePipelineCreateInfo pipeline_info{};
        pipeline_info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipeline_info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pipeline_info.stage.module = module;
        pipeline_info.stage.pName = "main";
        pipeline_info.layout = p.pipeline_layout;
        result = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info,
                                          nullptr, &p.pipeline);
        vkDestroyShaderModule(device, module, nullptr);
        if (result != VK_SUCCESS) {
            destroyPipeline(p);
            return VulkanContext::mapVulkanResult(result);
        }

        VkDescriptorSetLayout layouts[2] = {p.layout, p.layout};
        VkDescriptorSet sets[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
        VkDescriptorSetAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        alloc.descriptorPool = descriptor_pool;
        alloc.descriptorSetCount = 2;
        alloc.pSetLayouts = layouts;
        result = vkAllocateDescriptorSets(device, &alloc, sets);
        if (result != VK_SUCCESS) {
            destroyPipeline(p);
            return VulkanContext::mapVulkanResult(result);
        }
        p.set = sets[0];
        p.set_alt = sets[1];
        return Status::OK;
    }

    Status ensureSourcePipelines(VkSampler sampler) {
        if (sampler == VK_NULL_HANDLE) {
            return Status::ERR_INVALID_ARGUMENT;
        }
        if (source_sampler == sampler && preprocess.pipeline != VK_NULL_HANDLE &&
            synthesize.pipeline != VK_NULL_HANDLE) {
            return Status::OK;
        }
        destroyPipeline(preprocess);
        destroyPipeline(synthesize);
        source_sampler = sampler;
        const VkDescriptorType s = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        const VkDescriptorType img = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        VkDescriptorSetLayoutBinding preprocess_source = binding(0, s);
        preprocess_source.pImmutableSamplers = &source_sampler;
        VkDescriptorSetLayoutBinding synthesize_prev = binding(0, s);
        synthesize_prev.pImmutableSamplers = &source_sampler;
        VkDescriptorSetLayoutBinding synthesize_next = binding(1, s);
        synthesize_next.pImmutableSamplers = &source_sampler;
        Status status = createPipeline(
                preprocess, "preprocess",
                {preprocess_source, binding(1, img), binding(2, img)});
        if (status != Status::OK) {
            destroyPipeline(preprocess);
            source_sampler = VK_NULL_HANDLE;
            return status;
        }
        status = createPipeline(
                synthesize, "synthesize",
                {synthesize_prev, synthesize_next, binding(2, s), binding(3, s),
                 binding(4, s), binding(5, s), binding(6, img)});
        if (status != Status::OK) {
            destroyPipeline(preprocess);
            destroyPipeline(synthesize);
            source_sampler = VK_NULL_HANDLE;
            return status;
        }
        return Status::OK;
    }

    VkDescriptorSetLayoutBinding binding(uint32_t index, VkDescriptorType type,
                                         uint32_t count = 1) {
        VkDescriptorSetLayoutBinding b{};
        b.binding = index;
        b.descriptorType = type;
        b.descriptorCount = count;
        b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        return b;
    }

    void writeSampler(VkDescriptorSet set, uint32_t binding_index, VkImageView view,
                      VkSampler sampler, VkImageLayout layout) {
        VkDescriptorImageInfo info{};
        info.sampler = sampler;
        info.imageView = view;
        info.imageLayout = layout;
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.dstBinding = binding_index;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &info;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }

    void writeStorageImage(VkDescriptorSet set, uint32_t binding_index, VkImageView view) {
        VkDescriptorImageInfo info{};
        info.sampler = VK_NULL_HANDLE;
        info.imageView = view;
        info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.dstBinding = binding_index;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        write.pImageInfo = &info;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }

    void writeStorageBuffer(VkDescriptorSet set, uint32_t binding_index, VkBuffer buffer,
                            VkDeviceSize size) {
        VkDescriptorBufferInfo info{buffer, 0, size};
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.dstBinding = binding_index;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &info;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }

    PushConstants makePushConstants(const VideoGeometry& geometry, float timestep,
                                    int32_t flags, bool output_resolution = false) {
        PushConstants pc{};
        if (output_resolution) {
            pc.size[0] = static_cast<int32_t>(width);
            pc.size[1] = static_cast<int32_t>(height);
            pc.pad0[0] = static_cast<int32_t>(motion_width);
            pc.pad0[1] = static_cast<int32_t>(motion_height);
        } else {
            pc.size[0] = static_cast<int32_t>(motion_width);
            pc.size[1] = static_cast<int32_t>(motion_height);
        }
        // Normalized visible crop within the coded frame.
        uint32_t vx = geometry.visible_rect.width > 0 ? geometry.visible_rect.x : 0;
        uint32_t vy = geometry.visible_rect.height > 0 ? geometry.visible_rect.y : 0;
        uint32_t vw = geometry.visible_rect.width > 0 ? geometry.visible_rect.width
                                                      : geometry.coded_width;
        uint32_t vh = geometry.visible_rect.height > 0 ? geometry.visible_rect.height
                                                       : geometry.coded_height;
        if (geometry.visible_width > 0 && geometry.visible_rect.width == 0) {
            vw = std::min(geometry.visible_width, geometry.coded_width);
        }
        if (geometry.visible_height > 0 && geometry.visible_rect.height == 0) {
            vh = std::min(geometry.visible_height, geometry.coded_height);
        }
        const float cw = geometry.coded_width > 0 ? static_cast<float>(geometry.coded_width)
                                                  : static_cast<float>(width);
        const float ch = geometry.coded_height > 0
                ? static_cast<float>(geometry.coded_height)
                : static_cast<float>(height);
        pc.rect[0] = static_cast<float>(vx) / cw;
        pc.rect[1] = static_cast<float>(vy) / ch;
        pc.rect[2] = static_cast<float>(vw) / cw;
        pc.rect[3] = static_cast<float>(vh) / ch;
        if (pc.rect[2] <= 0.0f || pc.rect[3] <= 0.0f) {
            pc.rect[0] = 0.0f;
            pc.rect[1] = 0.0f;
            pc.rect[2] = 1.0f;
            pc.rect[3] = 1.0f;
        }
        pc.timestep = timestep;
        pc.confidenceThreshold = confidence_threshold;
        // Motion search happens on the half-resolution luma grid.
        pc.maxSearchRange = std::max(2.0f, max_search_range * 0.5f);
        pc.flags = flags;
        pc.rotation = 0.0f;
        pc.pixelAspect = 1.0f;
        return pc;
    }

    void dispatchGroups(VkCommandBuffer cmd, const Pipeline& p, const PushConstants& pc,
                        uint32_t gx, uint32_t gy, bool alt = false) {
        const VkDescriptorSet set = alt ? p.set_alt : p.set;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline_layout, 0, 1,
                                &set, 0, nullptr);
        vkCmdPushConstants(cmd, p.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                           sizeof(PushConstants), &pc);
        vkCmdDispatch(cmd, gx, gy, 1);
    }

    void dispatch(VkCommandBuffer cmd, const Pipeline& p, const PushConstants& pc,
                  uint32_t dispatch_width, uint32_t dispatch_height, bool alt = false) {
        const uint32_t gx = (dispatch_width + 15) / 16;
        const uint32_t gy = (dispatch_height + 15) / 16;
        dispatchGroups(cmd, p, pc, gx, gy, alt);
    }

    Status beginCommand() {
        if (fence_pending) {
            VkResult wait = vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX);
            if (wait != VK_SUCCESS) {
                return VulkanContext::mapVulkanResult(wait);
            }
            vkResetFences(device, 1, &fence);
            fence_pending = false;
        }
        vkResetCommandBuffer(command_buffer, 0);
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkResult result = vkBeginCommandBuffer(command_buffer, &begin);
        if (result != VK_SUCCESS) {
            return VulkanContext::mapVulkanResult(result);
        }
        return Status::OK;
    }

    Status submitAndWait() {
        VkResult result = vkEndCommandBuffer(command_buffer);
        if (result != VK_SUCCESS) {
            return VulkanContext::mapVulkanResult(result);
        }
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command_buffer;
        result = vkQueueSubmit(context->graphicsQueue(), 1, &submit, fence);
        if (result != VK_SUCCESS) {
            return VulkanContext::mapVulkanResult(result);
        }
        fence_pending = true;
        result = vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX);
        if (result != VK_SUCCESS) {
            return VulkanContext::mapVulkanResult(result);
        }
        vkResetFences(device, 1, &fence);
        fence_pending = false;
        return Status::OK;
    }

    void bindPreprocess(const SourceImage& src, const Image& luma, const Image& edge,
                        bool alt = false) {
        const VkDescriptorSet set = alt ? preprocess.set_alt : preprocess.set;
        writeSampler(set, 0, src.view, src.sampler, src.layout);
        writeStorageImage(set, 1, luma.view);
        writeStorageImage(set, 2, edge.view);
    }

    void bindClassify() {
        writeSampler(classify.set, 0, luma_prev.view, linear_sampler, VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(classify.set, 1, luma_next.view, linear_sampler, VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(classify.set, 2, edge_prev.view, linear_sampler, VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(classify.set, 3, edge_next.view, linear_sampler, VK_IMAGE_LAYOUT_GENERAL);
        writeStorageBuffer(classify.set, 4, stats_buffer, sizeof(GpuPairStats));
    }

    void bindTileMatch(const Image& luma_a, const Image& edge_a, const Image& luma_b,
                       const Image& edge_b, bool alt = false) {
        const VkDescriptorSet set = alt ? tile_match.set_alt : tile_match.set;
        writeSampler(set, 0, luma_a.view, linear_sampler, VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(set, 1, luma_b.view, linear_sampler, VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(set, 2, edge_a.view, linear_sampler, VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(set, 3, edge_b.view, linear_sampler, VK_IMAGE_LAYOUT_GENERAL);
        writeStorageImage(set, 4, flow_temp.view);
    }

    void bindFlowRefine(const Image& luma_a, const Image& edge_a, const Image& luma_b,
                        const Image& edge_b, const Image& out_flow, bool alt = false) {
        const VkDescriptorSet set = alt ? flow_refine.set_alt : flow_refine.set;
        writeSampler(set, 0, luma_a.view, linear_sampler, VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(set, 1, luma_b.view, linear_sampler, VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(set, 2, edge_a.view, linear_sampler, VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(set, 3, edge_b.view, linear_sampler, VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(set, 4, flow_temp.view, linear_sampler, VK_IMAGE_LAYOUT_GENERAL);
        writeStorageImage(set, 5, out_flow.view);
    }

    void bindMotionAndSynthesize(const SourceImage& prev, const SourceImage& next,
                                 VkImageView synth_output_view) {
        writeSampler(global_motion.set, 0, luma_prev.view, linear_sampler,
                     VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(global_motion.set, 1, luma_next.view, linear_sampler,
                     VK_IMAGE_LAYOUT_GENERAL);
        writeStorageBuffer(global_motion.set, 2, motion_buffer, 32);

        writeSampler(flow_confidence.set, 0, flow_forward.view, linear_sampler,
                     VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(flow_confidence.set, 1, flow_backward.view, linear_sampler,
                     VK_IMAGE_LAYOUT_GENERAL);
        writeStorageImage(flow_confidence.set, 2, confidence.view);
        writeStorageImage(flow_confidence.set, 3, occlusion.view);

        writeSampler(synthesize.set, 0, prev.view, prev.sampler, prev.layout);
        writeSampler(synthesize.set, 1, next.view, next.sampler, next.layout);
        writeSampler(synthesize.set, 2, flow_forward.view, linear_sampler,
                     VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(synthesize.set, 3, flow_backward.view, linear_sampler,
                     VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(synthesize.set, 4, confidence.view, linear_sampler,
                     VK_IMAGE_LAYOUT_GENERAL);
        writeSampler(synthesize.set, 5, occlusion.view, linear_sampler,
                     VK_IMAGE_LAYOUT_GENERAL);
        writeStorageImage(synthesize.set, 6, synth_output_view);
    }
};

VulkanFrameInterpolator::VulkanFrameInterpolator(VulkanContext* context)
    : context_(context), impl_(new Impl()) {
    if (context_ != nullptr) {
        impl_->context = context_;
        impl_->device = context_->device();
    }
}

VulkanFrameInterpolator::~VulkanFrameInterpolator() {
    release();
    delete impl_;
    impl_ = nullptr;
}

Status VulkanFrameInterpolator::configure(const VideoGeometry& geometry,
                                         const InterpolationConfig& config) {
    if (impl_ == nullptr || context_ == nullptr || impl_->device == VK_NULL_HANDLE) {
        return Status::ERR_INVALID_STATE;
    }
    geometry_ = geometry;
    config_ = config;
    if (!geometry.valid()) {
        return Status::BYPASS_GEOMETRY;
    }
    source_width_ = geometry.coded_width;
    source_height_ = geometry.coded_height;
    width_ = geometry.visible_width > 0 ? geometry.visible_width : geometry.coded_width;
    height_ = geometry.visible_height > 0 ? geometry.visible_height : geometry.coded_height;
    if (width_ == 0 || height_ == 0) {
        return Status::BYPASS_GEOMETRY;
    }
    if (width_ > 7680 || height_ > 4320 || source_width_ > 7680 || source_height_ > 4320) {
        return Status::BYPASS_GEOMETRY;
    }

    impl_->destroyAll();
    impl_->width = width_;
    impl_->height = height_;
    impl_->motion_width = std::max(1u, (width_ + 1) / 2);
    impl_->motion_height = std::max(1u, (height_ + 1) / 2);
    impl_->confidence_threshold = config_.confidence_threshold;
    impl_->max_search_range = static_cast<float>(std::max(2u, config_.max_search_range_px));

    VkResult result = VK_SUCCESS;
    VkDescriptorPoolSize pool_sizes[] = {
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 64},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 32},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8},
    };
    VkDescriptorPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pool_info.maxSets = 16;
    pool_info.poolSizeCount = 3;
    pool_info.pPoolSizes = pool_sizes;
    result = vkCreateDescriptorPool(impl_->device, &pool_info, nullptr,
                                    &impl_->descriptor_pool);
    if (result != VK_SUCCESS) {
        return VulkanContext::mapVulkanResult(result);
    }

    VkSamplerCreateInfo sampler_info{};
    sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler_info.magFilter = VK_FILTER_LINEAR;
    sampler_info.minFilter = VK_FILTER_LINEAR;
    sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.maxAnisotropy = 1.0f;
    result = vkCreateSampler(impl_->device, &sampler_info, nullptr, &impl_->linear_sampler);
    if (result != VK_SUCCESS) {
        return VulkanContext::mapVulkanResult(result);
    }

    Status status = context_->allocateCommandBuffers(1, &impl_->command_buffer);
    if (status != Status::OK) {
        return status;
    }
    status = context_->createFence(false, impl_->fence);
    if (status != Status::OK) {
        return status;
    }

    const VkImageUsageFlags storage_usage =
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if ((status = impl_->createInternalImage(impl_->motion_width, impl_->motion_height, VK_FORMAT_R8_UNORM,
                                             storage_usage, impl_->luma_prev)) != Status::OK ||
        (status = impl_->createInternalImage(impl_->motion_width, impl_->motion_height, VK_FORMAT_R8_UNORM,
                                             storage_usage, impl_->luma_next)) != Status::OK ||
        (status = impl_->createInternalImage(impl_->motion_width, impl_->motion_height, VK_FORMAT_R8_UNORM,
                                             storage_usage, impl_->edge_prev)) != Status::OK ||
        (status = impl_->createInternalImage(impl_->motion_width, impl_->motion_height, VK_FORMAT_R8_UNORM,
                                             storage_usage, impl_->edge_next)) != Status::OK ||
        (status = impl_->createInternalImage(impl_->motion_width, impl_->motion_height, VK_FORMAT_R16G16_SFLOAT,
                                             storage_usage, impl_->flow_temp)) != Status::OK ||
        (status = impl_->createInternalImage(impl_->motion_width, impl_->motion_height, VK_FORMAT_R16G16_SFLOAT,
                                             storage_usage, impl_->flow_forward)) != Status::OK ||
        (status = impl_->createInternalImage(impl_->motion_width, impl_->motion_height, VK_FORMAT_R16G16_SFLOAT,
                                             storage_usage, impl_->flow_backward)) != Status::OK ||
        (status = impl_->createInternalImage(impl_->motion_width, impl_->motion_height, VK_FORMAT_R16_SFLOAT,
                                             storage_usage, impl_->confidence)) != Status::OK ||
        (status = impl_->createInternalImage(impl_->motion_width, impl_->motion_height, VK_FORMAT_R8_UNORM,
                                             storage_usage, impl_->occlusion)) != Status::OK ||
        (status = impl_->createInternalImage(
                 width_, height_, VK_FORMAT_R8G8B8A8_UNORM,
                 storage_usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, impl_->output)) !=
                Status::OK) {
        impl_->destroyAll();
        return status;
    }

    status = context_->createHostBuffer(sizeof(GpuPairStats),
                                        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                        impl_->stats_buffer, impl_->stats_memory);
    if (status != Status::OK) {
        impl_->destroyAll();
        return status;
    }
    result = vkMapMemory(impl_->device, impl_->stats_memory, 0, sizeof(GpuPairStats), 0,
                         reinterpret_cast<void**>(&impl_->stats_mapped));
    if (result != VK_SUCCESS) {
        impl_->destroyAll();
        return VulkanContext::mapVulkanResult(result);
    }
    status = context_->createHostBuffer(32, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                        impl_->motion_buffer, impl_->motion_memory);
    if (status != Status::OK) {
        impl_->destroyAll();
        return status;
    }
    result = vkMapMemory(impl_->device, impl_->motion_memory, 0, 32, 0,
                         reinterpret_cast<void**>(&impl_->motion_mapped));
    if (result != VK_SUCCESS) {
        impl_->destroyAll();
        return VulkanContext::mapVulkanResult(result);
    }

    const VkDescriptorType s = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorType img = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const VkDescriptorType buf = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;

    if ((status = impl_->createPipeline(
                 impl_->classify, "classify",
                 {impl_->binding(0, s), impl_->binding(1, s), impl_->binding(2, s),
                  impl_->binding(3, s), impl_->binding(4, buf)})) != Status::OK ||
        (status = impl_->createPipeline(
                 impl_->global_motion, "global_motion",
                 {impl_->binding(0, s), impl_->binding(1, s), impl_->binding(2, buf)})) !=
                Status::OK ||
        (status = impl_->createPipeline(
                 impl_->tile_match, "tile_match",
                 {impl_->binding(0, s), impl_->binding(1, s), impl_->binding(2, s),
                  impl_->binding(3, s), impl_->binding(4, img)})) != Status::OK ||
        (status = impl_->createPipeline(
                 impl_->flow_refine, "flow_refine",
                 {impl_->binding(0, s), impl_->binding(1, s), impl_->binding(2, s),
                  impl_->binding(3, s), impl_->binding(4, s), impl_->binding(5, img)})) !=
                Status::OK ||
        (status = impl_->createPipeline(
                 impl_->flow_confidence, "flow_confidence",
                 {impl_->binding(0, s), impl_->binding(1, s), impl_->binding(2, img),
                  impl_->binding(3, img)})) != Status::OK) {
        impl_->destroyAll();
        return status;
    }

    impl_->configured = true;
    motion_ = MotionField{};
    return Status::OK;
}

Status VulkanFrameInterpolator::preprocessPair(const SourceImage& prev,
                                               const SourceImage& next) {
    if (!impl_->configured) {
        return Status::ERR_INVALID_STATE;
    }
    if (prev.image == VK_NULL_HANDLE || next.image == VK_NULL_HANDLE ||
        prev.width != source_width_ || prev.height != source_height_ ||
        next.width != source_width_ || next.height != source_height_) {
        return Status::BYPASS_GEOMETRY;
    }
    Status status = impl_->ensureSourcePipelines(prev.sampler);
    if (status != Status::OK) {
        return status;
    }
    status = impl_->beginCommand();
    if (status != Status::OK) {
        return status;
    }
    const PushConstants pc = impl_->makePushConstants(geometry_, 0.0f, 0);
    impl_->bindPreprocess(prev, impl_->luma_prev, impl_->edge_prev);
    impl_->dispatch(impl_->command_buffer, impl_->preprocess, pc, impl_->motion_width, impl_->motion_height);
    imageBarrier(impl_->command_buffer, impl_->luma_prev.image, VK_IMAGE_LAYOUT_GENERAL,
                 VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    imageBarrier(impl_->command_buffer, impl_->edge_prev.image, VK_IMAGE_LAYOUT_GENERAL,
                 VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    impl_->bindPreprocess(next, impl_->luma_next, impl_->edge_next, true);
    impl_->dispatch(impl_->command_buffer, impl_->preprocess, pc, impl_->motion_width, impl_->motion_height, true);
    imageBarrier(impl_->command_buffer, impl_->luma_next.image, VK_IMAGE_LAYOUT_GENERAL,
                 VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    imageBarrier(impl_->command_buffer, impl_->edge_next.image, VK_IMAGE_LAYOUT_GENERAL,
                 VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    return impl_->submitAndWait();
}

Status VulkanFrameInterpolator::classifyPair(const SourceImage& prev, const SourceImage& next,
                                             bool temporal_reset, PairMetrics& metrics,
                                             FramePairFlags& flags) {
    if (!impl_->configured || prev.image == VK_NULL_HANDLE || next.image == VK_NULL_HANDLE) {
        return Status::ERR_INVALID_STATE;
    }
    if (prev.width != source_width_ || prev.height != source_height_ ||
        next.width != source_width_ || next.height != source_height_) {
        return Status::BYPASS_GEOMETRY;
    }
    std::memset(impl_->stats_mapped, 0, sizeof(GpuPairStats));
    Status status = impl_->ensureSourcePipelines(prev.sampler);
    if (status != Status::OK) {
        return status;
    }
    status = impl_->beginCommand();
    if (status != Status::OK) {
        return status;
    }
    const PushConstants pc = impl_->makePushConstants(geometry_, 0.0f, 0);
    impl_->bindPreprocess(prev, impl_->luma_prev, impl_->edge_prev);
    impl_->dispatch(impl_->command_buffer, impl_->preprocess, pc, impl_->motion_width, impl_->motion_height);
    imageBarrier(impl_->command_buffer, impl_->luma_prev.image, VK_IMAGE_LAYOUT_GENERAL,
                 VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    imageBarrier(impl_->command_buffer, impl_->edge_prev.image, VK_IMAGE_LAYOUT_GENERAL,
                 VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    impl_->bindPreprocess(next, impl_->luma_next, impl_->edge_next, true);
    impl_->dispatch(impl_->command_buffer, impl_->preprocess, pc, impl_->motion_width, impl_->motion_height, true);
    imageBarrier(impl_->command_buffer, impl_->luma_next.image, VK_IMAGE_LAYOUT_GENERAL,
                 VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    imageBarrier(impl_->command_buffer, impl_->edge_next.image, VK_IMAGE_LAYOUT_GENERAL,
                 VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    impl_->bindClassify();
    impl_->dispatch(impl_->command_buffer, impl_->classify, pc, impl_->motion_width, impl_->motion_height);
    status = impl_->submitAndWait();
    if (status != Status::OK) {
        return status;
    }
    metrics = metricsFromGpuStats(*impl_->stats_mapped);
    flags = classifyPairMetrics(metrics, config_, temporal_reset);
    return Status::OK;
}

Status VulkanFrameInterpolator::processPair(const SourceImage& prev, const SourceImage& next,
                                            float timestep, const FramePairFlags& flags,
                                            OutputImage& out) {
    if (!impl_->configured || prev.image == VK_NULL_HANDLE || next.image == VK_NULL_HANDLE) {
        return Status::ERR_INVALID_STATE;
    }
    if (prev.width != source_width_ || prev.height != source_height_ ||
        next.width != source_width_ || next.height != source_height_) {
        return Status::BYPASS_GEOMETRY;
    }

    VkImageView target_view = impl_->output.view;
    const bool internal_output = out.image == VK_NULL_HANDLE;
    if (!internal_output) {
        if (out.view == VK_NULL_HANDLE || out.width != width_ || out.height != height_) {
            return Status::ERR_INVALID_ARGUMENT;
        }
        target_view = out.view;
    }

    const int32_t flags_bits = (flags.isCut ? 1 : 0) | (flags.isStatic ? 2 : 0) |
                               (flags.temporalReset ? 4 : 0);
    const PushConstants pc = impl_->makePushConstants(geometry_, timestep, flags_bits, false);
    const PushConstants pc_output =
            impl_->makePushConstants(geometry_, timestep, flags_bits, true);
    Status status = impl_->ensureSourcePipelines(prev.sampler);
    if (status != Status::OK) {
        return status;
    }
    status = impl_->beginCommand();
    if (status != Status::OK) {
        return status;
    }

    impl_->bindMotionAndSynthesize(prev, next, target_view);

    if (!flags.isCut && !flags.isStatic) {
        impl_->bindPreprocess(prev, impl_->luma_prev, impl_->edge_prev);
        impl_->dispatch(impl_->command_buffer, impl_->preprocess, pc, impl_->motion_width, impl_->motion_height);
        impl_->bindPreprocess(next, impl_->luma_next, impl_->edge_next, true);
        impl_->dispatch(impl_->command_buffer, impl_->preprocess, pc, impl_->motion_width, impl_->motion_height, true);
        imageBarrier(impl_->command_buffer, impl_->luma_prev.image, VK_IMAGE_LAYOUT_GENERAL,
                     VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                     VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        imageBarrier(impl_->command_buffer, impl_->luma_next.image, VK_IMAGE_LAYOUT_GENERAL,
                     VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                     VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        imageBarrier(impl_->command_buffer, impl_->edge_prev.image, VK_IMAGE_LAYOUT_GENERAL,
                     VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                     VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        imageBarrier(impl_->command_buffer, impl_->edge_next.image, VK_IMAGE_LAYOUT_GENERAL,
                     VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                     VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

        impl_->dispatchGroups(impl_->command_buffer, impl_->global_motion, pc, 1, 1);

        // Forward flow: prev -> next.
        impl_->bindTileMatch(impl_->luma_prev, impl_->edge_prev, impl_->luma_next,
                             impl_->edge_next);
        impl_->dispatchGroups(impl_->command_buffer, impl_->tile_match, pc,
                              std::max(1u, (impl_->motion_width + 31) / 32),
                              std::max(1u, (impl_->motion_height + 31) / 32));
        imageBarrier(impl_->command_buffer, impl_->flow_temp.image, VK_IMAGE_LAYOUT_GENERAL,
                     VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                     VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        impl_->bindFlowRefine(impl_->luma_prev, impl_->edge_prev, impl_->luma_next,
                              impl_->edge_next, impl_->flow_forward);
        impl_->dispatch(impl_->command_buffer, impl_->flow_refine, pc, impl_->motion_width, impl_->motion_height);
        imageBarrier(impl_->command_buffer, impl_->flow_forward.image,
                     VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        imageBarrier(impl_->command_buffer, impl_->flow_temp.image, VK_IMAGE_LAYOUT_GENERAL,
                     VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                     VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

        // Backward flow: next -> prev.
        impl_->bindTileMatch(impl_->luma_next, impl_->edge_next, impl_->luma_prev,
                             impl_->edge_prev, true);
        impl_->dispatchGroups(impl_->command_buffer, impl_->tile_match, pc,
                              std::max(1u, (impl_->motion_width + 31) / 32),
                              std::max(1u, (impl_->motion_height + 31) / 32), true);
        imageBarrier(impl_->command_buffer, impl_->flow_temp.image, VK_IMAGE_LAYOUT_GENERAL,
                     VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                     VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        impl_->bindFlowRefine(impl_->luma_next, impl_->edge_next, impl_->luma_prev,
                              impl_->edge_prev, impl_->flow_backward, true);
        impl_->dispatch(impl_->command_buffer, impl_->flow_refine, pc, impl_->motion_width, impl_->motion_height, true);
        imageBarrier(impl_->command_buffer, impl_->flow_backward.image,
                     VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

        impl_->bindMotionAndSynthesize(prev, next, target_view);
        impl_->dispatch(impl_->command_buffer, impl_->flow_confidence, pc, impl_->motion_width, impl_->motion_height);
        imageBarrier(impl_->command_buffer, impl_->confidence.image,
                     VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        imageBarrier(impl_->command_buffer, impl_->occlusion.image,
                     VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }

    impl_->dispatch(impl_->command_buffer, impl_->synthesize, pc_output, width_, height_);
    imageBarrier(impl_->command_buffer,
                 internal_output ? impl_->output.image : out.image,
                 VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                 VK_ACCESS_SHADER_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT);

    status = impl_->submitAndWait();
    if (status != Status::OK) {
        return status;
    }

    motion_.valid = !flags.isCut && !flags.isStatic;
    if (motion_.valid) {
        motion_.forward = impl_->flow_forward.image;
        motion_.backward = impl_->flow_backward.image;
        motion_.confidence = impl_->confidence.image;
        motion_.occlusion = impl_->occlusion.image;
        motion_.global_motion = {impl_->motion_mapped[0], impl_->motion_mapped[1],
                                 impl_->motion_mapped[2] > 0.5f};
    } else {
        motion_.global_motion = {};
    }

    if (internal_output) {
        out.width = width_;
        out.height = height_;
        out.image = impl_->output.image;
        out.view = impl_->output.view;
        out.layout = VK_IMAGE_LAYOUT_GENERAL;
        out.format = VK_FORMAT_R8G8B8A8_UNORM;
    }
    return Status::OK;
}

Status VulkanFrameInterpolator::release() {
    if (impl_ != nullptr) {
        impl_->destroyAll();
        // The VulkanContext owns the device; release() is terminal and must not
        // touch it again from later calls or the destructor.
        impl_->device = VK_NULL_HANDLE;
        impl_->context = nullptr;
        impl_->configured = false;
    }
    context_ = nullptr;
    return Status::OK;
}

Status VulkanFrameInterpolator::createSourceImage(uint32_t width, uint32_t height,
                                                  VkFormat format, SourceImage& out,
                                                  VkDeviceMemory* out_memory) {
    if (!impl_->configured || width == 0 || height == 0) {
        return Status::ERR_INVALID_STATE;
    }
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    Status status = context_->createImage(
            width, height, format,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, image, memory);
    if (status != Status::OK) {
        return status;
    }
    VkImageViewCreateInfo view_info{};
    view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view_info.image = image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = format;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(impl_->device, &view_info, nullptr, &view) != VK_SUCCESS) {
        context_->destroyImage(image, memory);
        return Status::ERR_OUT_OF_MEMORY;
    }
    VkSamplerCreateInfo sampler_info{};
    sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler_info.magFilter = VK_FILTER_LINEAR;
    sampler_info.minFilter = VK_FILTER_LINEAR;
    sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler sampler = VK_NULL_HANDLE;
    if (vkCreateSampler(impl_->device, &sampler_info, nullptr, &sampler) != VK_SUCCESS) {
        vkDestroyImageView(impl_->device, view, nullptr);
        context_->destroyImage(image, memory);
        return Status::ERR_OUT_OF_MEMORY;
    }
    out = SourceImage{};
    out.width = width;
    out.height = height;
    out.image = image;
    out.view = view;
    out.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    out.format = format;
    out.sampler = sampler;
    out.color_space = ColorSpace::Bt709Limited;
    if (out_memory != nullptr) {
        *out_memory = memory;
    } else {
        // Store in a sentinel map so destroy can still work through caller-provided pointer.
        *out_memory = VK_NULL_HANDLE;
    }
    return Status::OK;
}

Status VulkanFrameInterpolator::uploadRgba(const SourceImage& image, const uint8_t* rgba) {
    if (!impl_->configured || image.image == VK_NULL_HANDLE || rgba == nullptr) {
        return Status::ERR_INVALID_ARGUMENT;
    }
    const VkDeviceSize size = static_cast<VkDeviceSize>(image.width) * image.height * 4;
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceMemory staging_memory = VK_NULL_HANDLE;
    Status status = context_->createDeviceBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                                 staging, staging_memory);
    if (status != Status::OK) {
        return status;
    }
    void* mapped = nullptr;
    if (vkMapMemory(impl_->device, staging_memory, 0, size, 0, &mapped) != VK_SUCCESS) {
        context_->destroyBuffer(staging, staging_memory);
        return Status::ERR_OUT_OF_MEMORY;
    }
    std::memcpy(mapped, rgba, size);
    vkUnmapMemory(impl_->device, staging_memory);

    VkCommandBuffer cmd = context_->beginSingleTimeCommands();
    if (cmd == VK_NULL_HANDLE) {
        context_->destroyBuffer(staging, staging_memory);
        return Status::ERR_INVALID_STATE;
    }
    imageBarrier(cmd, image.image, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region{};
    region.bufferOffset = 0;
    region.bufferRowLength = 0;
    region.bufferImageHeight = 0;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageOffset = {0, 0, 0};
    region.imageExtent = {image.width, image.height, 1};
    vkCmdCopyBufferToImage(cmd, staging, image.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    imageBarrier(cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    status = context_->endSingleTimeCommands(cmd);
    context_->destroyBuffer(staging, staging_memory);
    return status;
}

Status VulkanFrameInterpolator::createOutputImage(OutputImage& out) {
    if (!impl_->configured) {
        return Status::ERR_INVALID_STATE;
    }
    out = OutputImage{};
    out.width = width_;
    out.height = height_;
    out.format = VK_FORMAT_R8G8B8A8_UNORM;
    out.layout = VK_IMAGE_LAYOUT_GENERAL;
    Status status = context_->createImage(
            width_, height_, out.format,
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, out.image, out.test_memory);
    if (status != Status::OK) {
        return status;
    }
    VkImageViewCreateInfo view_info{};
    view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view_info.image = out.image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = out.format;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(impl_->device, &view_info, nullptr, &out.view) != VK_SUCCESS) {
        return Status::ERR_OUT_OF_MEMORY;
    }
    VkCommandBuffer cmd = context_->beginSingleTimeCommands();
    if (cmd == VK_NULL_HANDLE) {
        return Status::ERR_INVALID_STATE;
    }
    imageBarrier(cmd, out.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0,
                 VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    return context_->endSingleTimeCommands(cmd);
}

Status VulkanFrameInterpolator::readOutput(const OutputImage& out,
                                           std::vector<uint8_t>& rgba) {
    if (out.image == VK_NULL_HANDLE || out.width == 0 || out.height == 0) {
        return Status::ERR_INVALID_ARGUMENT;
    }
    const VkDeviceSize size = static_cast<VkDeviceSize>(out.width) * out.height * 4;
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceMemory staging_memory = VK_NULL_HANDLE;
    Status status = context_->createDeviceBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                                 staging, staging_memory);
    if (status != Status::OK) {
        return status;
    }
    VkCommandBuffer cmd = context_->beginSingleTimeCommands();
    if (cmd == VK_NULL_HANDLE) {
        context_->destroyBuffer(staging, staging_memory);
        return Status::ERR_INVALID_STATE;
    }
    imageBarrier(cmd, out.image, VK_IMAGE_LAYOUT_GENERAL,
                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
                 VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {out.width, out.height, 1};
    vkCmdCopyImageToBuffer(cmd, out.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging, 1,
                           &region);
    imageBarrier(cmd, out.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_READ_BIT,
                 VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    status = context_->endSingleTimeCommands(cmd);
    if (status != Status::OK) {
        context_->destroyBuffer(staging, staging_memory);
        return status;
    }
    void* mapped = nullptr;
    if (vkMapMemory(impl_->device, staging_memory, 0, size, 0, &mapped) != VK_SUCCESS) {
        context_->destroyBuffer(staging, staging_memory);
        return Status::ERR_OUT_OF_MEMORY;
    }
    rgba.resize(size);
    std::memcpy(rgba.data(), mapped, size);
    vkUnmapMemory(impl_->device, staging_memory);
    context_->destroyBuffer(staging, staging_memory);
    return Status::OK;
}

void VulkanFrameInterpolator::destroySourceImage(SourceImage& image, VkDeviceMemory memory) {
    if (impl_ != nullptr && impl_->device != VK_NULL_HANDLE) {
        if (image.sampler != VK_NULL_HANDLE) {
            vkDestroySampler(impl_->device, image.sampler, nullptr);
        }
        if (image.view != VK_NULL_HANDLE) {
            vkDestroyImageView(impl_->device, image.view, nullptr);
        }
        if (image.image != VK_NULL_HANDLE) {
            vkDestroyImage(impl_->device, image.image, nullptr);
        }
        if (memory != VK_NULL_HANDLE) {
            vkFreeMemory(impl_->device, memory, nullptr);
        }
    }
    image = SourceImage{};
}

void VulkanFrameInterpolator::destroyOutputImage(OutputImage& image) {
    if (impl_ != nullptr && impl_->device != VK_NULL_HANDLE) {
        if (image.view != VK_NULL_HANDLE && image.view != impl_->output.view) {
            vkDestroyImageView(impl_->device, image.view, nullptr);
        }
        if (image.image != VK_NULL_HANDLE && image.image != impl_->output.image) {
            if (image.test_memory != VK_NULL_HANDLE && impl_->context != nullptr) {
                impl_->context->destroyImage(image.image, image.test_memory);
            } else {
                vkDestroyImage(impl_->device, image.image, nullptr);
            }
        } else if (image.test_memory != VK_NULL_HANDLE && impl_->context != nullptr) {
            impl_->context->destroyImage(image.image, image.test_memory);
        }
    }
    image = OutputImage{};
}

}  // namespace anicli::fg
