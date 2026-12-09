#include "renderer/rt/RayTracingPass.h"

#include "core/Log.h"
#include "renderer/VulkanFunctions.h"
#include "renderer/gpu/GpuImageUtils.h"

#include <algorithm>
#include <cstring>
#include <fstream>

namespace vke {
namespace {

constexpr VkFormat kRtFormat = VK_FORMAT_R8G8B8A8_UNORM;

VkDeviceSize AlignUp(VkDeviceSize value, VkDeviceSize alignment) {
    if (alignment <= 1) {
        return value;
    }
    return (value + alignment - 1) / alignment * alignment;
}

bool ReadFileBytes(const std::filesystem::path& path, std::vector<char>& out) {
    std::ifstream file(path, std::ios::ate | std::ios::binary);
    if (!file.is_open()) {
        VKE_ERROR("无法打开光追着色器: %ls", path.c_str());
        return false;
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        VKE_ERROR("光追着色器为空: %ls", path.c_str());
        return false;
    }
    out.resize(static_cast<size_t>(size));
    file.seekg(0, std::ios::beg);
    file.read(out.data(), size);
    return true;
}

VkShaderModule CreateShaderModule(VkDevice device, const std::vector<char>& code) {
    VkShaderModuleCreateInfo createInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    createInfo.codeSize = code.size();
    createInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
    VkShaderModule module = VK_NULL_HANDLE;
    if (vk::vkCreateShaderModule(device, &createInfo, nullptr, &module) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return module;
}

} // namespace

bool RayTracingPass::Init(VkDevice device, VkPhysicalDevice physicalDevice,
                          const VkPhysicalDeviceMemoryProperties& memoryProperties,
                          const std::filesystem::path& shaderDir, VkPipelineCache pipelineCache) {
    m_device = device;
    m_physicalDevice = physicalDevice;
    m_memoryProperties = memoryProperties;
    m_shaderDir = shaderDir;
    m_pipelineCache = pipelineCache;

    if (device == VK_NULL_HANDLE || vk::vkCreateRayTracingPipelinesKHR == nullptr ||
        vk::vkGetRayTracingShaderGroupHandlesKHR == nullptr || vk::vkCmdTraceRaysKHR == nullptr ||
        vk::vkGetPhysicalDeviceProperties2 == nullptr) {
        VKE_LOG("光追管线未启用（缺少设备扩展或函数）");
        return false;
    }

    // 查询 SBT 对齐要求。
    VkPhysicalDeviceRayTracingPipelinePropertiesKHR rtProperties{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 properties2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties2.pNext = &rtProperties;
    vk::vkGetPhysicalDeviceProperties2(physicalDevice, &properties2);
    m_handleSize = rtProperties.shaderGroupHandleSize;
    const uint32_t handleAlignment = rtProperties.shaderGroupHandleAlignment;
    m_baseAlignment = std::max<uint32_t>(64u, rtProperties.shaderGroupBaseAlignment);
    m_recordSize = static_cast<uint32_t>(AlignUp(m_handleSize, handleAlignment));
    if (m_recordSize == 0) {
        VKE_LOG("光追管线属性异常，SBT 无法构建");
        return false;
    }

    if (!CreateSampler()) {
        return false;
    }

    // 描述符布局：TLAS / 输出存储图像 / 网格地址表 / 上一帧累积图。
    VkDescriptorSetLayoutBinding bindings[4]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_RAYGEN_BIT_KHR;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_RAYGEN_BIT_KHR;
    bindings[2].binding = 2;
    bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[2].descriptorCount = 1;
    bindings[2].stageFlags = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
    bindings[3].binding = 3;
    bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[3].descriptorCount = 1;
    bindings[3].stageFlags = VK_SHADER_STAGE_RAYGEN_BIT_KHR;

    VkDescriptorSetLayoutCreateInfo layoutInfo{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layoutInfo.bindingCount = 4;
    layoutInfo.pBindings = bindings;
    if (vk::vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &m_setLayout) != VK_SUCCESS) {
        VKE_ERROR("光追描述符布局创建失败");
        return false;
    }

    VkDescriptorPoolSize poolSizes[4] = {
        {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, kFrameSlots},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kFrameSlots},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kFrameSlots},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kFrameSlots},
    };
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = kFrameSlots;
    poolInfo.poolSizeCount = 4;
    poolInfo.pPoolSizes = poolSizes;
    if (vk::vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_pool) != VK_SUCCESS) {
        VKE_ERROR("光追描述符池创建失败");
        return false;
    }

    std::vector<VkDescriptorSetLayout> layouts(kFrameSlots, m_setLayout);
    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_pool;
    allocateInfo.descriptorSetCount = kFrameSlots;
    allocateInfo.pSetLayouts = layouts.data();
    m_sets.resize(kFrameSlots, VK_NULL_HANDLE);
    if (vk::vkAllocateDescriptorSets(device, &allocateInfo, m_sets.data()) != VK_SUCCESS) {
        VKE_ERROR("光追描述符集分配失败");
        return false;
    }

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_RAYGEN_BIT_KHR;
    pushRange.size = sizeof(PushConstants);

    VkPipelineLayoutCreateInfo pipelineLayoutInfo{
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &m_setLayout;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &pushRange;
    if (vk::vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &m_layout) != VK_SUCCESS) {
        VKE_ERROR("光追管线布局创建失败");
        return false;
    }

    // 四种模式各自一条管线；失败的模式会在录制时回退到 Beauty。
    CreatePipeline(m_pipelines[kModeBeauty], "raytracing.rgen.spv", "raytracing.rmiss.spv",
                   "raytracing.rchit.spv");
    CreatePipeline(m_pipelines[kModePathTracing], "path_tracing.rgen.spv",
                   "path_tracing.rmiss.spv", "path_tracing.rchit.spv");
    CreatePipeline(m_pipelines[kModeVolume], "volume.rgen.spv", "raytracing.rmiss.spv",
                   "raytracing.rchit.spv");
    CreatePipeline(m_pipelines[kModeWhitted], "whitted.rgen.spv", "whitted.rmiss.spv",
                   "whitted.rchit.spv");

    if (m_pipelines[kModeBeauty].pipeline == VK_NULL_HANDLE) {
        VKE_ERROR("光追 Beauty 管线创建失败，实验性光追关闭");
        return false;
    }

    m_enabled = true;
    VKE_LOG("光追管线已就绪（SBT 记录 %u 字节，模式: Beauty%s%s%s）", m_recordSize,
            ModeAvailable(kModePathTracing) ? " / PathTracing" : "",
            ModeAvailable(kModeVolume) ? " / Volume" : "",
            ModeAvailable(kModeWhitted) ? " / Whitted" : "");
    return true;
}

bool RayTracingPass::CreateSampler() {
    VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    samplerInfo.magFilter = VK_FILTER_LINEAR;
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.maxLod = 0.0f;
    if (vk::vkCreateSampler(m_device, &samplerInfo, nullptr, &m_sampler) != VK_SUCCESS) {
        VKE_ERROR("光追累积采样器创建失败");
        return false;
    }
    return true;
}

bool RayTracingPass::CreatePipeline(PipelineState& state, const char* rgenName,
                                    const char* rmissName, const char* rchitName) {
    std::vector<char> rgenCode;
    std::vector<char> rmissCode;
    std::vector<char> rchitCode;
    if (!ReadFileBytes(m_shaderDir / rgenName, rgenCode) ||
        !ReadFileBytes(m_shaderDir / rmissName, rmissCode) ||
        !ReadFileBytes(m_shaderDir / rchitName, rchitCode)) {
        return false;
    }

    VkShaderModule modules[3] = {CreateShaderModule(m_device, rgenCode),
                                 CreateShaderModule(m_device, rmissCode),
                                 CreateShaderModule(m_device, rchitCode)};
    if (modules[0] == VK_NULL_HANDLE || modules[1] == VK_NULL_HANDLE ||
        modules[2] == VK_NULL_HANDLE) {
        VKE_ERROR("光追着色器模块创建失败");
        for (VkShaderModule module : modules) {
            if (module != VK_NULL_HANDLE) {
                vk::vkDestroyShaderModule(m_device, module, nullptr);
            }
        }
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[3]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_RAYGEN_BIT_KHR;
    stages[0].module = modules[0];
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_MISS_BIT_KHR;
    stages[1].module = modules[1];
    stages[1].pName = "main";
    stages[2].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[2].stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
    stages[2].module = modules[2];
    stages[2].pName = "main";

    VkRayTracingShaderGroupCreateInfoKHR groups[3]{};
    for (VkRayTracingShaderGroupCreateInfoKHR& group : groups) {
        group.sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
        group.generalShader = VK_SHADER_UNUSED_KHR;
        group.closestHitShader = VK_SHADER_UNUSED_KHR;
        group.anyHitShader = VK_SHADER_UNUSED_KHR;
        group.intersectionShader = VK_SHADER_UNUSED_KHR;
    }
    groups[0].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
    groups[0].generalShader = 0;
    groups[1].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
    groups[1].generalShader = 1;
    groups[2].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
    groups[2].closestHitShader = 2;

    VkRayTracingPipelineCreateInfoKHR pipelineInfo{
        VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR};
    pipelineInfo.stageCount = 3;
    pipelineInfo.pStages = stages;
    pipelineInfo.groupCount = 3;
    pipelineInfo.pGroups = groups;
    pipelineInfo.maxPipelineRayRecursionDepth = 1;
    pipelineInfo.layout = m_layout;

    const VkResult result = vk::vkCreateRayTracingPipelinesKHR(
        m_device, VK_NULL_HANDLE, m_pipelineCache, 1, &pipelineInfo, nullptr, &state.pipeline);

    for (VkShaderModule module : modules) {
        vk::vkDestroyShaderModule(m_device, module, nullptr);
    }

    if (result != VK_SUCCESS) {
        VKE_ERROR("光追管线创建失败（%s）: %d", rgenName, static_cast<int>(result));
        state.pipeline = VK_NULL_HANDLE;
        return false;
    }

    if (!CreateShaderBindingTable(state)) {
        DestroyPipelineState(state);
        return false;
    }
    return true;
}

bool RayTracingPass::CreateShaderBindingTable(PipelineState& state) {
    const uint32_t handleCount = 3;
    std::vector<uint8_t> handles(handleCount * m_handleSize);
    if (vk::vkGetRayTracingShaderGroupHandlesKHR(m_device, state.pipeline, 0, handleCount,
                                                 handles.size(), handles.data()) != VK_SUCCESS) {
        VKE_ERROR("读取光追着色器组句柄失败");
        return false;
    }

    // raygen / miss / hit 三个区域各自按 baseAlignment 对齐。
    const VkDeviceSize allocationSize = static_cast<VkDeviceSize>(m_recordSize) * 3 +
                                        static_cast<VkDeviceSize>(m_baseAlignment) * 4;
    if (!gpu::CreateBuffer(m_device, m_memoryProperties, allocationSize,
                           VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR |
                               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                               VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                           state.sbtBuffer)) {
        VKE_ERROR("SBT 缓冲创建失败");
        return false;
    }

    state.sbtAddress = gpu::BufferDeviceAddress(m_device, state.sbtBuffer.buffer);
    const VkDeviceSize baseAlignment = m_baseAlignment;
    const VkDeviceSize alignedBase = AlignUp(state.sbtAddress, baseAlignment);
    state.raygenOffset = static_cast<uint32_t>(alignedBase - state.sbtAddress);
    state.missOffset = static_cast<uint32_t>(
        AlignUp(state.sbtAddress + state.raygenOffset + m_recordSize, baseAlignment) -
        state.sbtAddress);
    state.hitOffset = static_cast<uint32_t>(
        AlignUp(state.sbtAddress + state.missOffset + m_recordSize, baseAlignment) -
        state.sbtAddress);
    if (static_cast<VkDeviceSize>(state.hitOffset) + m_recordSize > allocationSize) {
        VKE_ERROR("SBT 偏移超出缓冲范围");
        gpu::DestroyGpuBuffer(m_device, state.sbtBuffer);
        return false;
    }

    void* mapped = nullptr;
    if (vk::vkMapMemory(m_device, state.sbtBuffer.memory, 0, allocationSize, 0, &mapped) !=
        VK_SUCCESS) {
        VKE_ERROR("SBT 缓冲映射失败");
        gpu::DestroyGpuBuffer(m_device, state.sbtBuffer);
        return false;
    }
    std::memset(mapped, 0, static_cast<size_t>(allocationSize));
    auto* base = static_cast<uint8_t*>(mapped);
    std::memcpy(base + state.raygenOffset, handles.data() + 0 * m_handleSize, m_handleSize);
    std::memcpy(base + state.missOffset, handles.data() + 1 * m_handleSize, m_handleSize);
    std::memcpy(base + state.hitOffset, handles.data() + 2 * m_handleSize, m_handleSize);
    vk::vkUnmapMemory(m_device, state.sbtBuffer.memory);

    state.raygenRegion = {state.sbtAddress + state.raygenOffset, m_recordSize, m_recordSize};
    state.missRegion = {state.sbtAddress + state.missOffset, m_recordSize, m_recordSize};
    state.hitRegion = {state.sbtAddress + state.hitOffset, m_recordSize, m_recordSize};
    state.callableRegion = {};
    return true;
}

void RayTracingPass::DestroyPipelineState(PipelineState& state) {
    if (m_device != VK_NULL_HANDLE) {
        gpu::DestroyGpuBuffer(m_device, state.sbtBuffer);
        if (state.pipeline != VK_NULL_HANDLE) {
            vk::vkDestroyPipeline(m_device, state.pipeline, nullptr);
        }
    }
    state = {};
}

bool RayTracingPass::ModeAvailable(int mode) const {
    return mode >= 0 && mode < kModeCount && m_pipelines[mode].pipeline != VK_NULL_HANDLE;
}

bool RayTracingPass::CreateOutputs(VkExtent2D extent) {
    DestroyOutputs();
    if (!m_enabled || extent.width == 0 || extent.height == 0) {
        return false;
    }

    m_extent = extent;
    m_images.assign(kFrameSlots, VK_NULL_HANDLE);
    m_memories.assign(kFrameSlots, VK_NULL_HANDLE);
    m_views.assign(kFrameSlots, VK_NULL_HANDLE);
    m_layoutReady.assign(kFrameSlots, false);

    for (uint32_t i = 0; i < kFrameSlots; ++i) {
        if (!gpu::CreateImage(m_device, m_memoryProperties, extent.width, extent.height, kRtFormat,
                              VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                              VK_SAMPLE_COUNT_1_BIT, 1, m_images[i], m_memories[i])) {
            VKE_ERROR("光追输出图像创建失败");
            DestroyOutputs();
            return false;
        }
        m_views[i] = gpu::CreateImageView(m_device, m_images[i], kRtFormat, VK_IMAGE_ASPECT_COLOR_BIT);
        if (m_views[i] == VK_NULL_HANDLE) {
            VKE_ERROR("光追输出视图创建失败");
            DestroyOutputs();
            return false;
        }
    }
    return true;
}

void RayTracingPass::DestroyOutputs() {
    if (m_device == VK_NULL_HANDLE) {
        return;
    }
    for (size_t i = 0; i < m_views.size(); ++i) {
        gpu::DestroyGpuImageView(m_device, m_views[i]);
    }
    if (m_memories.size() == m_images.size()) {
        for (size_t i = 0; i < m_images.size(); ++i) {
            if (m_images[i] != VK_NULL_HANDLE) {
                vk::vkDestroyImage(m_device, m_images[i], nullptr);
                m_images[i] = VK_NULL_HANDLE;
            }
            if (m_memories[i] != VK_NULL_HANDLE) {
                vk::vkFreeMemory(m_device, m_memories[i], nullptr);
                m_memories[i] = VK_NULL_HANDLE;
            }
        }
    } else {
        for (VkImage image : m_images) {
            if (image != VK_NULL_HANDLE) {
                vk::vkDestroyImage(m_device, image, nullptr);
            }
        }
        for (VkDeviceMemory memory : m_memories) {
            if (memory != VK_NULL_HANDLE) {
                vk::vkFreeMemory(m_device, memory, nullptr);
            }
        }
    }
    m_images.clear();
    m_memories.clear();
    m_views.clear();
    m_layoutReady.clear();
    m_extent = {};
}

VkImageView RayTracingPass::OutputView(uint32_t frameIndex) const {
    return frameIndex < m_views.size() ? m_views[frameIndex] : VK_NULL_HANDLE;
}

VkImage RayTracingPass::OutputImage(uint32_t frameIndex) const {
    return frameIndex < m_images.size() ? m_images[frameIndex] : VK_NULL_HANDLE;
}

void RayTracingPass::UpdateMeshTable(const std::vector<MeshTableEntry>& entries) {
    if (!m_enabled) {
        return;
    }
    if (entries.empty()) {
        m_meshTableCount = 0;
        return;
    }

    const VkDeviceSize required = static_cast<VkDeviceSize>(entries.size() * sizeof(MeshTableEntry));
    if (m_meshTableBuffer.buffer == VK_NULL_HANDLE || required > m_meshTableCapacity) {
        gpu::DestroyGpuBuffer(m_device, m_meshTableBuffer);
        const VkDeviceSize capacity = std::max(required, static_cast<VkDeviceSize>(4096));
        if (!gpu::CreateBuffer(m_device, m_memoryProperties, capacity,
                               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                   VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                               m_meshTableBuffer)) {
            VKE_ERROR("网格地址表缓冲创建失败");
            m_meshTableCapacity = 0;
            m_meshTableCount = 0;
            return;
        }
        m_meshTableCapacity = capacity;
    }

    void* mapped = nullptr;
    if (vk::vkMapMemory(m_device, m_meshTableBuffer.memory, 0, required, 0, &mapped) != VK_SUCCESS) {
        VKE_ERROR("网格地址表缓冲映射失败");
        m_meshTableCount = 0;
        return;
    }
    std::memcpy(mapped, entries.data(), static_cast<size_t>(required));
    vk::vkUnmapMemory(m_device, m_meshTableBuffer.memory);
    m_meshTableCount = static_cast<uint32_t>(entries.size());
}

void RayTracingPass::Record(VkCommandBuffer commandBuffer, uint32_t frameIndex,
                            VkAccelerationStructureKHR tlas, VkExtent2D extent, int mode,
                            const PushConstants& pushConstants) {
    if (frameIndex >= m_images.size() || tlas == VK_NULL_HANDLE || m_meshTableCount == 0 ||
        m_meshTableBuffer.buffer == VK_NULL_HANDLE || extent.width != m_extent.width ||
        extent.height != m_extent.height) {
        return;
    }

    // 模式回退：不可用时使用 Beauty，保证视口始终有内容。
    if (!ModeAvailable(mode)) {
        mode = kModeBeauty;
    }
    if (m_pipelines[mode].pipeline == VK_NULL_HANDLE) {
        return;
    }
    PipelineState& state = m_pipelines[mode];

    // 渐进累积读取上一帧写入的另一张图像（双缓冲下恰好是另一个帧槽）。
    const uint32_t previousIndex = (frameIndex + kFrameSlots - 1) % kFrameSlots;

    // 上一帧图像若从未被写过，先转到可采样布局，避免描述符布局不匹配。
    if (!m_layoutReady[previousIndex]) {
        gpu::ImageBarrier(commandBuffer, m_images[previousIndex], VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0,
                          VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                          VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR);
        m_layoutReady[previousIndex] = true;
    }

    // 每帧刷新绑定：TLAS / 输出图像 / 网格地址表 / 上一帧累积图。
    VkAccelerationStructureKHR accelerationStructure = tlas;
    VkWriteDescriptorSetAccelerationStructureKHR asWrite{
        VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    asWrite.accelerationStructureCount = 1;
    asWrite.pAccelerationStructures = &accelerationStructure;

    VkDescriptorImageInfo imageInfo{};
    imageInfo.imageView = m_views[frameIndex];
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

    VkDescriptorBufferInfo bufferInfo{};
    bufferInfo.buffer = m_meshTableBuffer.buffer;
    bufferInfo.offset = 0;
    bufferInfo.range = VK_WHOLE_SIZE;

    VkDescriptorImageInfo previousInfo{};
    previousInfo.sampler = m_sampler;
    previousInfo.imageView = m_views[previousIndex];
    previousInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet writes[4]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].pNext = &asWrite;
    writes[0].dstSet = m_sets[frameIndex];
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = m_sets[frameIndex];
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[1].pImageInfo = &imageInfo;
    writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[2].dstSet = m_sets[frameIndex];
    writes[2].dstBinding = 2;
    writes[2].descriptorCount = 1;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[2].pBufferInfo = &bufferInfo;
    writes[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[3].dstSet = m_sets[frameIndex];
    writes[3].dstBinding = 3;
    writes[3].descriptorCount = 1;
    writes[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[3].pImageInfo = &previousInfo;
    vk::vkUpdateDescriptorSets(m_device, 4, writes, 0, nullptr);

    gpu::ImageBarrier(commandBuffer, m_images[frameIndex], VK_IMAGE_ASPECT_COLOR_BIT,
                      m_layoutReady[frameIndex] ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                                : VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_GENERAL,
                      m_layoutReady[frameIndex] ? VK_ACCESS_SHADER_READ_BIT
                                                : static_cast<VkAccessFlags>(0),
                      VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                      VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR);
    m_layoutReady[frameIndex] = true;

    vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, state.pipeline);
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, m_layout,
                                0, 1, &m_sets[frameIndex], 0, nullptr);
    vk::vkCmdPushConstants(commandBuffer, m_layout, VK_SHADER_STAGE_RAYGEN_BIT_KHR, 0,
                           sizeof(PushConstants), &pushConstants);
    vk::vkCmdTraceRaysKHR(commandBuffer, &state.raygenRegion, &state.missRegion, &state.hitRegion,
                          &state.callableRegion, extent.width, extent.height, 1);

    gpu::ImageBarrier(commandBuffer, m_images[frameIndex], VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

void RayTracingPass::Shutdown() {
    DestroyOutputs();
    for (PipelineState& state : m_pipelines) {
        DestroyPipelineState(state);
    }
    if (m_device != VK_NULL_HANDLE) {
        gpu::DestroyGpuBuffer(m_device, m_meshTableBuffer);
    }
    m_meshTableCapacity = 0;
    m_meshTableCount = 0;

    if (m_device != VK_NULL_HANDLE && m_sampler != VK_NULL_HANDLE) {
        vk::vkDestroySampler(m_device, m_sampler, nullptr);
        m_sampler = VK_NULL_HANDLE;
    }
    if (m_device != VK_NULL_HANDLE && m_layout != VK_NULL_HANDLE) {
        vk::vkDestroyPipelineLayout(m_device, m_layout, nullptr);
        m_layout = VK_NULL_HANDLE;
    }
    m_sets.clear();
    if (m_device != VK_NULL_HANDLE && m_pool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(m_device, m_pool, nullptr);
        m_pool = VK_NULL_HANDLE;
    }
    if (m_device != VK_NULL_HANDLE && m_setLayout != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorSetLayout(m_device, m_setLayout, nullptr);
        m_setLayout = VK_NULL_HANDLE;
    }
    m_enabled = false;
    m_device = VK_NULL_HANDLE;
}

} // namespace vke
