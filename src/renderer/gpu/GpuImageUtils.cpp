#include "renderer/gpu/GpuImageUtils.h"

#include "core/Log.h"
#include "renderer/VulkanFunctions.h"

#include <cstring>

namespace vke::gpu {

uint32_t FindMemoryType(const VkPhysicalDeviceMemoryProperties& memoryProperties,
                        uint32_t typeFilter, VkMemoryPropertyFlags properties) {
    for (uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i) {
        if ((typeFilter & (1u << i)) &&
            (memoryProperties.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    return UINT32_MAX;
}

bool CreateImage(VkDevice device, const VkPhysicalDeviceMemoryProperties& memoryProperties,
                 uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage,
                 VkSampleCountFlagBits samples, uint32_t mipLevels, VkImage& image,
                 VkDeviceMemory& memory, uint32_t arrayLayers, VkImageCreateFlags flags) {
    VkImageCreateInfo createInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    createInfo.flags = flags;
    createInfo.imageType = VK_IMAGE_TYPE_2D;
    createInfo.extent = {width, height, 1};
    createInfo.mipLevels = mipLevels;
    createInfo.arrayLayers = arrayLayers;
    createInfo.format = format;
    createInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    createInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    createInfo.usage = usage;
    createInfo.samples = samples;
    createInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VKE_VK_CHECK(vk::vkCreateImage(device, &createInfo, nullptr, &image));

    VkMemoryRequirements requirements{};
    vk::vkGetImageMemoryRequirements(device, image, &requirements);

    VkMemoryAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocateInfo.allocationSize = requirements.size;
    allocateInfo.memoryTypeIndex =
        FindMemoryType(memoryProperties, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

    VKE_VK_CHECK(vk::vkAllocateMemory(device, &allocateInfo, nullptr, &memory));
    VKE_VK_CHECK(vk::vkBindImageMemory(device, image, memory, 0));
    return true;
}

VkImageView CreateImageView(VkDevice device, VkImage image, VkFormat format,
                            VkImageAspectFlags aspect, VkImageViewType viewType,
                            uint32_t baseLayer, uint32_t layerCount, uint32_t mipLevels) {
    VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    viewInfo.image = image;
    viewInfo.viewType = viewType;
    viewInfo.format = format;
    viewInfo.subresourceRange.aspectMask = aspect;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = mipLevels;
    viewInfo.subresourceRange.baseArrayLayer = baseLayer;
    viewInfo.subresourceRange.layerCount = layerCount;

    VkImageView view = VK_NULL_HANDLE;
    if (vk::vkCreateImageView(device, &viewInfo, nullptr, &view) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return view;
}

bool CreateBuffer(VkDevice device, const VkPhysicalDeviceMemoryProperties& memoryProperties,
                  VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags properties,
                  GpuBuffer& outBuffer, const uint32_t* concurrentFamilies,
                  uint32_t concurrentFamilyCount) {
    VkBufferCreateInfo createInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    createInfo.size = size;
    createInfo.usage = usage;
    if (concurrentFamilies != nullptr && concurrentFamilyCount > 1) {
        createInfo.sharingMode = VK_SHARING_MODE_CONCURRENT;
        createInfo.queueFamilyIndexCount = concurrentFamilyCount;
        createInfo.pQueueFamilyIndices = concurrentFamilies;
    } else {
        createInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }
    VKE_VK_CHECK(vk::vkCreateBuffer(device, &createInfo, nullptr, &outBuffer.buffer));

    VkMemoryRequirements requirements{};
    vk::vkGetBufferMemoryRequirements(device, outBuffer.buffer, &requirements);

    VkMemoryAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocateInfo.allocationSize = requirements.size;
    allocateInfo.memoryTypeIndex = FindMemoryType(memoryProperties, requirements.memoryTypeBits, properties);

    VKE_VK_CHECK(vk::vkAllocateMemory(device, &allocateInfo, nullptr, &outBuffer.memory));
    VKE_VK_CHECK(vk::vkBindBufferMemory(device, outBuffer.buffer, outBuffer.memory, 0));
    return true;
}

bool UploadBuffer(VkDevice device, const VkPhysicalDeviceMemoryProperties& memoryProperties,
                  VkCommandPool commandPool, VkQueue queue, const void* data, VkDeviceSize size,
                  VkBufferUsageFlags usage, GpuBuffer& outBuffer) {
    GpuBuffer staging;
    if (!CreateBuffer(device, memoryProperties, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      staging)) {
        return false;
    }
    void* mapped = nullptr;
    if (vk::vkMapMemory(device, staging.memory, 0, size, 0, &mapped) != VK_SUCCESS) {
        return false;
    }
    std::memcpy(mapped, data, static_cast<size_t>(size));
    vk::vkUnmapMemory(device, staging.memory);

    if (!CreateBuffer(device, memoryProperties, size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, outBuffer)) {
        return false;
    }

    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    if (!BeginSingleTimeCommands(device, commandPool, commandBuffer)) {
        return false;
    }
    VkBufferCopy copyRegion{};
    copyRegion.size = size;
    vk::vkCmdCopyBuffer(commandBuffer, staging.buffer, outBuffer.buffer, 1, &copyRegion);

    VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask =
        VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = outBuffer.buffer;
    barrier.size = VK_WHOLE_SIZE;
    vk::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                             0, nullptr, 1, &barrier, 0, nullptr);

    const bool submitted = EndSingleTimeCommands(device, queue, commandPool, commandBuffer);
    DestroyGpuBuffer(device, staging);
    return submitted;
}

uint64_t BufferDeviceAddress(VkDevice device, VkBuffer buffer) {
    VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    info.buffer = buffer;
    return vk::vkGetBufferDeviceAddress(device, &info);
}

void ImageBarrier(VkCommandBuffer commandBuffer, VkImage image, VkImageAspectFlags aspect,
                  VkImageLayout oldLayout, VkImageLayout newLayout, VkAccessFlags srcAccess,
                  VkAccessFlags dstAccess, VkPipelineStageFlags srcStage,
                  VkPipelineStageFlags dstStage, uint32_t mipLevels, uint32_t layerCount,
                  uint32_t baseMipLevel, uint32_t baseArrayLayer) {
    if (image == VK_NULL_HANDLE) {
        return;
    }
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {aspect, baseMipLevel, mipLevels, baseArrayLayer, layerCount};
    barrier.srcAccessMask = srcAccess;
    barrier.dstAccessMask = dstAccess;
    vk::vkCmdPipelineBarrier(commandBuffer, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
}

void DestroyGpuImageView(VkDevice device, VkImageView& view) {
    if (view != VK_NULL_HANDLE) {
        vk::vkDestroyImageView(device, view, nullptr);
        view = VK_NULL_HANDLE;
    }
}

void DestroyGpuBuffer(VkDevice device, GpuBuffer& buffer) {
    if (buffer.buffer != VK_NULL_HANDLE) {
        vk::vkDestroyBuffer(device, buffer.buffer, nullptr);
        buffer.buffer = VK_NULL_HANDLE;
    }
    if (buffer.memory != VK_NULL_HANDLE) {
        vk::vkFreeMemory(device, buffer.memory, nullptr);
        buffer.memory = VK_NULL_HANDLE;
    }
}

void DestroyGpuImage(VkDevice device, VkImageView& view, VkImage& image,
                     VkDeviceMemory& memory) {
    DestroyGpuImageView(device, view);
    if (image != VK_NULL_HANDLE) {
        vk::vkDestroyImage(device, image, nullptr);
        image = VK_NULL_HANDLE;
    }
    if (memory != VK_NULL_HANDLE) {
        vk::vkFreeMemory(device, memory, nullptr);
        memory = VK_NULL_HANDLE;
    }
}

void DestroyGpuTexture(VkDevice device, GpuTexture& texture) {
    DestroyGpuImage(device, texture.view, texture.image, texture.memory);
    texture.mipLevels = 1;
}

bool BeginSingleTimeCommands(VkDevice device, VkCommandPool commandPool,
                             VkCommandBuffer& outCommandBuffer) {
    VkCommandBufferAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocateInfo.commandPool = commandPool;
    allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocateInfo.commandBufferCount = 1;
    VKE_VK_CHECK(vk::vkAllocateCommandBuffers(device, &allocateInfo, &outCommandBuffer));

    VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VKE_VK_CHECK(vk::vkBeginCommandBuffer(outCommandBuffer, &beginInfo));
    return true;
}

bool EndSingleTimeCommands(VkDevice device, VkQueue queue, VkCommandPool commandPool,
                           VkCommandBuffer commandBuffer) {
    VkResult result = vk::vkEndCommandBuffer(commandBuffer);
    if (result != VK_SUCCESS) {
        vk::vkFreeCommandBuffers(device, commandPool, 1, &commandBuffer);
        return false;
    }

    VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &commandBuffer;
    result = vk::vkQueueSubmit(queue, 1, &submitInfo, VK_NULL_HANDLE);
    if (result == VK_SUCCESS) {
        result = vk::vkQueueWaitIdle(queue);
    }
    vk::vkFreeCommandBuffers(device, commandPool, 1, &commandBuffer);
    return result == VK_SUCCESS;
}

} // namespace vke::gpu
