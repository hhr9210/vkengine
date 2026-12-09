#include "renderer/rt/AccelerationStructure.h"

#include "core/Log.h"
#include "renderer/VulkanFunctions.h"
#include "renderer/gpu/GpuImageUtils.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace vke {
namespace {

VkDeviceSize AlignUp(VkDeviceSize value, VkDeviceSize alignment) {
    if (alignment <= 1) {
        return value;
    }
    return (value + alignment - 1) / alignment * alignment;
}

// 构建前把已有数据（上传/主机写入）的可见性传递到加速结构构建阶段。
void RecordBuildBeginBarrier(VkCommandBuffer commandBuffer, VkPipelineStageFlags srcStage,
                             VkAccessFlags srcAccess) {
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = srcAccess;
    barrier.dstAccessMask =
        VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
    vk::vkCmdPipelineBarrier(commandBuffer, srcStage,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1,
                             &barrier, 0, nullptr, 0, nullptr);
}

// 构建完成后让后续管线能读取加速结构。
void RecordBuildEndBarrier(VkCommandBuffer commandBuffer) {
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    barrier.dstAccessMask =
        VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
    vk::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr, 0,
                             nullptr);
}

} // namespace

bool AccelerationStructure::Init(VkDevice device, VkPhysicalDevice physicalDevice,
                                 const VkPhysicalDeviceMemoryProperties& memoryProperties,
                                 VkCommandPool commandPool, VkQueue queue) {
    m_device = device;
    m_physicalDevice = physicalDevice;
    m_memoryProperties = memoryProperties;
    m_commandPool = commandPool;
    m_queue = queue;

    const bool functionsReady =
        vk::vkGetBufferDeviceAddress && vk::vkCreateAccelerationStructureKHR &&
        vk::vkDestroyAccelerationStructureKHR && vk::vkGetAccelerationStructureBuildSizesKHR &&
        vk::vkCmdBuildAccelerationStructuresKHR &&
        vk::vkGetAccelerationStructureDeviceAddressKHR;
    if (device == VK_NULL_HANDLE || commandPool == VK_NULL_HANDLE || queue == VK_NULL_HANDLE ||
        !functionsReady) {
        VKE_LOG("加速结构模块未启用（光追函数不可用）");
        m_enabled = false;
        return false;
    }

    // 多个 BLAS 共用一个 scratch 缓冲时，每个切片要满足驱动的偏移对齐要求。
    if (vk::vkGetPhysicalDeviceProperties2 != nullptr) {
        VkPhysicalDeviceAccelerationStructurePropertiesKHR properties{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
        VkPhysicalDeviceProperties2 properties2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        properties2.pNext = &properties;
        vk::vkGetPhysicalDeviceProperties2(physicalDevice, &properties2);
        m_scratchAlignment =
            std::max<uint32_t>(1u, properties.minAccelerationStructureScratchOffsetAlignment);
    }

    m_enabled = true;
    VKE_LOG("加速结构模块已启用（scratch 对齐 %u 字节）", m_scratchAlignment);
    return true;
}

void AccelerationStructure::Shutdown() {
    DestroyTlas();
    DestroyBlases();
    m_enabled = false;
    m_device = VK_NULL_HANDLE;
    m_physicalDevice = VK_NULL_HANDLE;
    m_commandPool = VK_NULL_HANDLE;
    m_queue = VK_NULL_HANDLE;
}

bool AccelerationStructure::CreateAccelerationStructure(VkDeviceSize size,
                                                        VkAccelerationStructureTypeKHR type,
                                                        GpuBuffer& buffer,
                                                        VkAccelerationStructureKHR& outAs,
                                                        uint64_t& outAddress) {
    if (!gpu::CreateBuffer(m_device, m_memoryProperties, size,
                           VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, buffer)) {
        return false;
    }

    VkAccelerationStructureCreateInfoKHR createInfo{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    createInfo.buffer = buffer.buffer;
    createInfo.offset = 0;
    createInfo.size = size;
    createInfo.type = type;
    if (vk::vkCreateAccelerationStructureKHR(m_device, &createInfo, nullptr, &outAs) != VK_SUCCESS) {
        VKE_ERROR("创建加速结构失败");
        DestroyAccelerationStructureResource(buffer, outAs);
        return false;
    }

    VkAccelerationStructureDeviceAddressInfoKHR addressInfo{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
    addressInfo.accelerationStructure = outAs;
    outAddress = vk::vkGetAccelerationStructureDeviceAddressKHR(m_device, &addressInfo);
    return true;
}

void AccelerationStructure::DestroyAccelerationStructureResource(GpuBuffer& buffer,
                                                                 VkAccelerationStructureKHR& as) {
    if (as != VK_NULL_HANDLE && vk::vkDestroyAccelerationStructureKHR) {
        vk::vkDestroyAccelerationStructureKHR(m_device, as, nullptr);
    }
    as = VK_NULL_HANDLE;
    gpu::DestroyGpuBuffer(m_device, buffer);
}

bool AccelerationStructure::CreateScratchBuffer(VkDeviceSize size, GpuBuffer& outBuffer) const {
    return gpu::CreateBuffer(m_device, m_memoryProperties, size,
                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                 VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, outBuffer);
}

void AccelerationStructure::DestroyBlases() {
    for (BlasResource& resource : m_blases) {
        DestroyAccelerationStructureResource(resource.buffer, resource.as);
    }
    m_blases.clear();
}

void AccelerationStructure::DestroyTlas() {
    DestroyAccelerationStructureResource(m_tlas.buffer, m_tlas.as);
    gpu::DestroyGpuBuffer(m_device, m_tlas.instanceBuffer);
    m_tlas.address = 0;
    m_tlas.instanceCount = 0;
    m_tlasInstanceCount = 0;
}

bool AccelerationStructure::BuildBlases(const std::vector<AsMeshInput>& meshes) {
    if (!m_enabled) {
        return false;
    }
    DestroyBlases();
    if (meshes.empty()) {
        return true;
    }

    const size_t count = meshes.size();
    std::vector<BlasResource> blases(count);
    std::vector<VkAccelerationStructureGeometryKHR> geometries(
        count, VkAccelerationStructureGeometryKHR{
                   VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR});
    std::vector<VkAccelerationStructureBuildGeometryInfoKHR> buildInfos(
        count, VkAccelerationStructureBuildGeometryInfoKHR{
                   VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR});
    std::vector<VkAccelerationStructureBuildSizesInfoKHR> sizes(
        count, VkAccelerationStructureBuildSizesInfoKHR{
                   VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR});
    std::vector<uint32_t> primitiveCounts(count, 0);
    std::vector<VkDeviceSize> scratchOffsets(count, 0);

    for (size_t i = 0; i < count; ++i) {
        const AsMeshInput& mesh = meshes[i];
        if (mesh.vertexBuffer == VK_NULL_HANDLE || mesh.indexBuffer == VK_NULL_HANDLE ||
            mesh.vertexCount == 0 || mesh.indexCount < 3 || mesh.vertexStride == 0) {
            VKE_ERROR("BLAS 构建输入无效（网格 %zu）", i);
            return false;
        }
        primitiveCounts[i] = mesh.indexCount / 3;

        VkAccelerationStructureGeometryTrianglesDataKHR triangles{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR};
        triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        triangles.vertexData.deviceAddress = gpu::BufferDeviceAddress(m_device, mesh.vertexBuffer);
        triangles.vertexStride = mesh.vertexStride;
        triangles.maxVertex = mesh.vertexCount - 1;
        triangles.indexType = VK_INDEX_TYPE_UINT32;
        triangles.indexData.deviceAddress = gpu::BufferDeviceAddress(m_device, mesh.indexBuffer);

        geometries[i].geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        geometries[i].flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
        geometries[i].geometry.triangles = triangles;

        VkAccelerationStructureBuildGeometryInfoKHR& buildInfo = buildInfos[i];
        buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        buildInfo.geometryCount = 1;
        buildInfo.pGeometries = &geometries[i];

        vk::vkGetAccelerationStructureBuildSizesKHR(
            m_device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &buildInfo,
            &primitiveCounts[i], &sizes[i]);
        if (sizes[i].accelerationStructureSize == 0) {
            VKE_ERROR("BLAS 大小查询失败（网格 %zu）", i);
            DestroyBlases();
            return false;
        }

        if (!CreateAccelerationStructure(sizes[i].accelerationStructureSize,
                                         VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
                                         blases[i].buffer, blases[i].as, blases[i].address)) {
            for (BlasResource& resource : blases) {
                DestroyAccelerationStructureResource(resource.buffer, resource.as);
            }
            return false;
        }
    }

    VkDeviceSize scratchTotal = 0;
    for (size_t i = 0; i < count; ++i) {
        scratchOffsets[i] = AlignUp(scratchTotal, m_scratchAlignment);
        scratchTotal = scratchOffsets[i] + sizes[i].buildScratchSize;
    }

    GpuBuffer scratch;
    if (!CreateScratchBuffer(scratchTotal, scratch)) {
        for (BlasResource& resource : blases) {
            DestroyAccelerationStructureResource(resource.buffer, resource.as);
        }
        return false;
    }
    const uint64_t scratchAddress = gpu::BufferDeviceAddress(m_device, scratch.buffer);

    std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges(count);
    std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> rangePointers(count, nullptr);
    for (size_t i = 0; i < count; ++i) {
        buildInfos[i].dstAccelerationStructure = blases[i].as;
        buildInfos[i].scratchData.deviceAddress = scratchAddress + scratchOffsets[i];
        ranges[i].primitiveCount = primitiveCounts[i];
        rangePointers[i] = &ranges[i];
    }

    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    bool ok = gpu::BeginSingleTimeCommands(m_device, m_commandPool, commandBuffer);
    if (ok) {
        RecordBuildBeginBarrier(commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                VK_ACCESS_MEMORY_WRITE_BIT);
        vk::vkCmdBuildAccelerationStructuresKHR(
            commandBuffer, static_cast<uint32_t>(count), buildInfos.data(), rangePointers.data());
        RecordBuildEndBarrier(commandBuffer);
        ok = gpu::EndSingleTimeCommands(m_device, m_queue, m_commandPool, commandBuffer);
    }
    gpu::DestroyGpuBuffer(m_device, scratch);

    if (!ok) {
        for (BlasResource& resource : blases) {
            DestroyAccelerationStructureResource(resource.buffer, resource.as);
        }
        VKE_ERROR("BLAS 构建提交失败");
        return false;
    }

    m_blases = std::move(blases);
    VKE_LOG("BLAS 构建完成: %zu 个网格", m_blases.size());
    return true;
}

bool AccelerationStructure::BuildTlas(const std::vector<AsInstanceInput>& instances) {
    if (!m_enabled) {
        return false;
    }
    DestroyTlas();
    if (instances.empty() || m_blases.empty()) {
        return true;
    }

    // 过滤掉无效网格索引，并转换为 Vulkan 的 3x4 行主序变换。
    std::vector<VkAccelerationStructureInstanceKHR> gpuInstances;
    gpuInstances.reserve(instances.size());
    for (const AsInstanceInput& instance : instances) {
        if (instance.meshIndex >= m_blases.size() ||
            m_blases[instance.meshIndex].address == 0) {
            continue;
        }
        VkAccelerationStructureInstanceKHR gpu{};
        const glm::mat4& matrix = instance.transform;
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 4; ++col) {
                gpu.transform.matrix[row][col] = matrix[col][row];
            }
        }
        gpu.instanceCustomIndex = instance.meshIndex;
        gpu.mask = 0xFF;
        gpu.instanceShaderBindingTableRecordOffset = 0;
        gpu.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        gpu.accelerationStructureReference = m_blases[instance.meshIndex].address;
        gpuInstances.push_back(gpu);
    }
    if (gpuInstances.empty()) {
        return true;
    }

    const VkDeviceSize instanceBytes =
        static_cast<VkDeviceSize>(sizeof(VkAccelerationStructureInstanceKHR) *
                                  gpuInstances.size());
    if (!gpu::CreateBuffer(m_device, m_memoryProperties, instanceBytes,
                           VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                               VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                           m_tlas.instanceBuffer)) {
        VKE_ERROR("TLAS 实例缓冲创建失败");
        return false;
    }

    void* mapped = nullptr;
    if (vk::vkMapMemory(m_device, m_tlas.instanceBuffer.memory, 0, instanceBytes, 0, &mapped) !=
        VK_SUCCESS) {
        VKE_ERROR("TLAS 实例缓冲映射失败");
        DestroyTlas();
        return false;
    }
    std::memcpy(mapped, gpuInstances.data(), static_cast<size_t>(instanceBytes));
    vk::vkUnmapMemory(m_device, m_tlas.instanceBuffer.memory);

    VkAccelerationStructureGeometryKHR geometry{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    geometry.geometry.instances.sType =
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    geometry.geometry.instances.arrayOfPointers = VK_FALSE;
    geometry.geometry.instances.data.deviceAddress =
        gpu::BufferDeviceAddress(m_device, m_tlas.instanceBuffer.buffer);

    const uint32_t primitiveCount = static_cast<uint32_t>(gpuInstances.size());
    VkAccelerationStructureBuildGeometryInfoKHR buildInfo{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    buildInfo.geometryCount = 1;
    buildInfo.pGeometries = &geometry;

    VkAccelerationStructureBuildSizesInfoKHR sizes{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vk::vkGetAccelerationStructureBuildSizesKHR(m_device,
                                                VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                                &buildInfo, &primitiveCount, &sizes);
    if (sizes.accelerationStructureSize == 0) {
        VKE_ERROR("TLAS 大小查询失败");
        DestroyTlas();
        return false;
    }

    if (!CreateAccelerationStructure(sizes.accelerationStructureSize,
                                     VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
                                     m_tlas.buffer, m_tlas.as, m_tlas.address)) {
        DestroyTlas();
        return false;
    }

    GpuBuffer scratch;
    if (!CreateScratchBuffer(sizes.buildScratchSize, scratch)) {
        DestroyTlas();
        return false;
    }

    buildInfo.dstAccelerationStructure = m_tlas.as;
    buildInfo.scratchData.deviceAddress = gpu::BufferDeviceAddress(m_device, scratch.buffer);

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = primitiveCount;
    const VkAccelerationStructureBuildRangeInfoKHR* rangePointer = &range;

    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    bool ok = gpu::BeginSingleTimeCommands(m_device, m_commandPool, commandBuffer);
    if (ok) {
        // 实例数据由主机写入，需要把 HOST 写入也纳入依赖。
        RecordBuildBeginBarrier(commandBuffer,
                                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                                VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT);
        vk::vkCmdBuildAccelerationStructuresKHR(commandBuffer, 1, &buildInfo, &rangePointer);
        RecordBuildEndBarrier(commandBuffer);
        ok = gpu::EndSingleTimeCommands(m_device, m_queue, m_commandPool, commandBuffer);
    }
    gpu::DestroyGpuBuffer(m_device, scratch);

    if (!ok) {
        VKE_ERROR("TLAS 构建提交失败");
        DestroyTlas();
        return false;
    }

    m_tlas.instanceCount = primitiveCount;
    m_tlasInstanceCount = primitiveCount;
    VKE_LOG("TLAS 构建完成: %u 实例", primitiveCount);
    return true;
}

} // namespace vke
