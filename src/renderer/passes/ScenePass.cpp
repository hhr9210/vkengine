#include "renderer/passes/ScenePass.h"

#include "renderer/Renderer.h"

#include "core/Camera.h"
#include "renderer/gpu/GpuImageUtils.h"

#include <algorithm>
#include <cmath>

namespace vke {

uint64_t ScenePass::ComputeSignature(const Renderer& renderer,
                                     const glm::mat4& viewProjection,
                                     uint32_t frameIndex) const {
    using SceneObjectDesc = Renderer::SceneObjectDesc;

    uint64_t hash = 1469598103934665603ull;
    auto mix = [&hash](const void* data, size_t size) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) {
            hash ^= static_cast<uint64_t>(bytes[i]);
            hash *= 1099511628211ull;
        }
    };

    mix(&viewProjection, sizeof(viewProjection));
    mix(&renderer.m_settings.frustumCulling, sizeof(renderer.m_settings.frustumCulling));
    mix(&renderer.m_settings.lod, sizeof(renderer.m_settings.lod));
    mix(&renderer.m_settings.lodBias, sizeof(renderer.m_settings.lodBias));
    mix(&renderer.m_settings.occlusionCulling, sizeof(renderer.m_settings.occlusionCulling));
    // 遮挡剔除依赖上一帧深度，结果会逐帧变化，缓存必须每帧失效。
    // GPU-driven 路径不使用 CPU 遮挡剔除，因此无需按帧失效。
    if (renderer.m_settings.occlusionCulling && !renderer.m_settings.gpuDriven) {
        mix(&frameIndex, sizeof(frameIndex));
    }

    const uint64_t meshCount = renderer.m_meshes.size();
    mix(&meshCount, sizeof(meshCount));
    const uint64_t instanceCount = renderer.m_drawInstances.size();
    mix(&instanceCount, sizeof(instanceCount));
    for (const SceneObjectDesc& instance : renderer.m_drawInstances) {
        mix(&instance.meshIndex, sizeof(instance.meshIndex));
        mix(&instance.materialIndex, sizeof(instance.materialIndex));
        mix(&instance.visible, sizeof(instance.visible));
        mix(&instance.transform.position, sizeof(instance.transform.position));
        mix(&instance.transform.rotation, sizeof(instance.transform.rotation));
        mix(&instance.transform.scale, sizeof(instance.transform.scale));
        // 父级变化会改变世界矩阵，必须参与缓存签名。
        mix(&instance.parent, sizeof(instance.parent));

        // 混合模式变化会改变透明列表的归属，必须参与缓存签名。
        const int alphaMode = instance.materialIndex < renderer.m_materials.size()
                                  ? renderer.m_materials[instance.materialIndex].alphaMode
                                  : 0;
        mix(&alphaMode, sizeof(alphaMode));
    }
    return hash;
}

void ScenePass::PrepareBatches(Renderer& renderer, const Camera& camera, uint32_t frameIndex) {
    using SceneObjectDesc = Renderer::SceneObjectDesc;
    constexpr uint32_t kMaxInstances = Renderer::kMaxInstances;

    // 剔除 / 合批结果缓存：相机与实例状态不变时直接沿用当前帧槽的上一份结果。
    const uint64_t sceneSignature =
        ComputeSignature(renderer, camera.ViewProjection(), frameIndex);
    if (!m_cacheInitialized || sceneSignature != m_lastSignature) {
        m_cacheInitialized = true;
        m_lastSignature = sceneSignature;
        m_cacheValid[0] = false;
        m_cacheValid[1] = false;
    }

    std::vector<SceneDrawGroup>& sceneGroups = m_groups[frameIndex];
    std::vector<TransparentDraw>& transparentDraws = m_transparentDraws[frameIndex];
    if (!m_cacheValid[frameIndex]) {
        // 视锥剔除 + LOD 选择（仅相机视角）
        renderer.CullInstances(camera);
        // 遮挡剔除：使用上一帧回读的低分辨率深度做保守测试。
        renderer.ApplyOcclusionCulling(camera, frameIndex);
        m_visibleCountPerFrame[frameIndex] = static_cast<uint32_t>(renderer.m_visibleInstances.size());

        // 按实际网格（含 LOD）+ 材质排序合批，并把可见实例的模型矩阵写入当前帧槽的实例存储缓冲。
        sceneGroups.clear();
        transparentDraws.clear();
        std::sort(renderer.m_visibleInstances.begin(), renderer.m_visibleInstances.end(),
                  [&renderer](const Renderer::VisibleInstance& a,
                              const Renderer::VisibleInstance& b) {
                      if (a.meshIndex != b.meshIndex) {
                          return a.meshIndex < b.meshIndex;
                      }
                      const uint32_t materialA = renderer.m_drawInstances[a.objectIndex].materialIndex;
                      const uint32_t materialB = renderer.m_drawInstances[b.objectIndex].materialIndex;
                      return materialA < materialB;
                  });
        if (frameIndex < renderer.m_instanceMapped.size() &&
            renderer.m_instanceMapped[frameIndex] != nullptr) {
            auto* matrices = static_cast<glm::mat4*>(renderer.m_instanceMapped[frameIndex]);
            const glm::vec3 cameraPos = camera.Position();
            uint32_t written = 0;
            for (const Renderer::VisibleInstance& visible : renderer.m_visibleInstances) {
                if (written >= kMaxInstances) {
                    break;
                }
                const SceneObjectDesc& instance = renderer.m_drawInstances[visible.objectIndex];
                if (sceneGroups.empty() || sceneGroups.back().meshIndex != visible.meshIndex ||
                    sceneGroups.back().materialIndex != instance.materialIndex) {
                    sceneGroups.push_back({visible.meshIndex, instance.materialIndex, written, 0});
                }
                ++sceneGroups.back().instanceCount;

                const glm::mat4 model = renderer.WorldTransform(visible.objectIndex);
                // 透明实例单独记录，稍后按相机距离从远到近逐个绘制。
                if (instance.materialIndex < renderer.m_materials.size() &&
                    renderer.m_materials[instance.materialIndex].alphaMode == 2) {
                    const glm::vec3 position(model[3]);
                    const glm::vec3 delta = position - cameraPos;
                    transparentDraws.push_back({visible.meshIndex, instance.materialIndex, written,
                                                glm::dot(delta, delta)});
                }
                matrices[written++] = model;
            }
        }
        std::sort(transparentDraws.begin(), transparentDraws.end(),
                  [](const TransparentDraw& a, const TransparentDraw& b) {
                      return a.distanceSquared > b.distanceSquared;
                  });
        m_cacheValid[frameIndex] = true;
    }
    renderer.m_visibleInstanceCount = m_visibleCountPerFrame[frameIndex];
}

// GPU-driven 合批：实例数据每次重建（相机与变换可能逐帧变化），
// 交给 cull.comp 做视锥剔除并填充间接命令的实例数；CPU 只保留透明实例的前向绘制。
void ScenePass::PrepareGpuBatches(Renderer& renderer, const Camera& camera, uint32_t frameIndex) {
    m_gpuGroups[frameIndex].clear();
    m_gpuGroupCount[frameIndex] = 0;
    m_gpuInstanceCount[frameIndex] = 0;

    if (frameIndex >= renderer.m_gpuInstanceInputMapped.size() ||
        frameIndex >= renderer.m_gpuIndirectMapped.size() ||
        renderer.m_gpuInstanceInputMapped[frameIndex] == nullptr ||
        renderer.m_gpuIndirectMapped[frameIndex] == nullptr) {
        return;
    }

    struct GpuItem {
        uint32_t meshIndex = 0;
        uint32_t materialIndex = 0;
        glm::mat4 model{1.0f};
        glm::vec4 sphere{0.0f};
    };

    const float projectionScale =
        std::abs(camera.Projection()[1][1]) * static_cast<float>(renderer.m_viewportExtent.height) *
        0.5f;
    const float lodBias = std::max(renderer.m_settings.lodBias, 0.05f);
    const glm::vec3 cameraPosition = camera.Position();

    std::vector<GpuItem> items;
    items.reserve(renderer.m_drawInstances.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(renderer.m_drawInstances.size()); ++i) {
        const Renderer::SceneObjectDesc& instance = renderer.m_drawInstances[i];
        if (!instance.visible || instance.decal || instance.meshIndex >= renderer.m_meshes.size() ||
            instance.materialIndex >= renderer.m_materials.size()) {
            continue;
        }
        // 透明实例仍走 CPU 距离排序，不参与 GPU 合批。
        if (renderer.m_materials[instance.materialIndex].alphaMode == 2) {
            continue;
        }

        const Renderer::GpuMesh& mesh = renderer.m_meshes[instance.meshIndex];
        const glm::mat4 model = renderer.WorldTransform(i);
        const glm::vec3 center = glm::vec3(model * glm::vec4(mesh.boundsCenter, 1.0f));
        const float scale =
            std::max({glm::length(glm::vec3(model[0])), glm::length(glm::vec3(model[1])),
                      glm::length(glm::vec3(model[2]))});
        const float radius = mesh.boundsRadius * scale;

        // LOD 选择与 CPU 剔除保持一致（按投影屏幕半径）。
        uint32_t meshIndex = instance.meshIndex;
        if (renderer.m_settings.lod && instance.meshIndex < renderer.m_meshLods.size()) {
            const float distance = std::max(glm::length(center - cameraPosition), 1.0e-3f);
            const float pixelRadius = radius * projectionScale / distance * lodBias;
            const uint32_t lod = pixelRadius > 180.0f ? 0u : (pixelRadius > 60.0f ? 1u : 2u);
            const std::array<uint32_t, 3>& lods = renderer.m_meshLods[instance.meshIndex];
            if (lods[lod] < renderer.m_meshes.size()) {
                meshIndex = lods[lod];
            }
        }

        GpuItem item;
        item.meshIndex = meshIndex;
        item.materialIndex = instance.materialIndex;
        item.model = model;
        item.sphere = glm::vec4(center, radius);
        items.push_back(item);
    }

    std::sort(items.begin(), items.end(), [](const GpuItem& a, const GpuItem& b) {
        if (a.meshIndex != b.meshIndex) {
            return a.meshIndex < b.meshIndex;
        }
        return a.materialIndex < b.materialIndex;
    });

    auto* input = static_cast<Renderer::GpuCullInstance*>(
        renderer.m_gpuInstanceInputMapped[frameIndex]);
    auto* indirect =
        static_cast<VkDrawIndexedIndirectCommand*>(renderer.m_gpuIndirectMapped[frameIndex]);

    std::vector<SceneDrawGroup>& groups = m_gpuGroups[frameIndex];
    uint32_t written = 0;
    for (const GpuItem& item : items) {
        if (written >= Renderer::kMaxInstances || groups.size() >= Renderer::kMaxGpuDrawGroups) {
            break;
        }
        if (groups.empty() || groups.back().meshIndex != item.meshIndex ||
            groups.back().materialIndex != item.materialIndex) {
            groups.push_back({item.meshIndex, item.materialIndex, written, 0});
        }
        ++groups.back().instanceCount;

        input[written].model = item.model;
        input[written].sphere = item.sphere;
        input[written].info = glm::uvec4(static_cast<uint32_t>(groups.size() - 1), 0u, 0u, 0u);
        ++written;
    }

    // 间接命令的静态字段由 CPU 填写；实例数 / 首实例由 GPU 前缀和阶段写入。
    const size_t groupCount = std::min<size_t>(groups.size(), Renderer::kMaxGpuDrawGroups);
    for (size_t g = 0; g < groupCount; ++g) {
        indirect[g].indexCount = renderer.m_meshes[groups[g].meshIndex].indexCount;
        indirect[g].instanceCount = 0;
        indirect[g].firstIndex = 0;
        indirect[g].vertexOffset = 0;
        indirect[g].firstInstance = 0;
    }
    m_gpuGroupCount[frameIndex] = static_cast<uint32_t>(groupCount);
    m_gpuInstanceCount[frameIndex] = written;
}

void ScenePass::DrawGroupIndirect(Renderer& renderer, VkCommandBuffer commandBuffer,
                                  const SceneDrawGroup& group, VkPipeline pipeline,
                                  uint32_t groupIndex, uint32_t frameIndex) {
    using GpuMesh = Renderer::GpuMesh;

    if (frameIndex >= renderer.m_gpuIndirectBuffers.size()) {
        return;
    }
    const GpuMesh& mesh = renderer.m_meshes[group.meshIndex];
    VkDeviceSize offset = 0;
    vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                renderer.m_meshPipelineLayout, 1, 1,
                                &renderer.m_bindlessMaterialSet, 0, nullptr);
    Renderer::MaterialPushConstants materialPush{};
    materialPush.materialIndex = group.materialIndex;
    if (renderer.m_settings.virtualTextures && renderer.m_vt.gpuReady && renderer.m_vt.valid &&
        group.materialIndex == renderer.m_vt.materialIndex) {
        materialPush.vtEnabled = 1u;
        materialPush.vtTilesX = renderer.m_vt.tilesX;
        materialPush.vtTilesY = renderer.m_vt.tilesY;
    }
    vk::vkCmdPushConstants(commandBuffer, renderer.m_meshPipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(materialPush), &materialPush);
    vk::vkCmdBindVertexBuffers(commandBuffer, 0, 1, &mesh.vertexBuffer.buffer, &offset);
    vk::vkCmdBindIndexBuffer(commandBuffer, mesh.indexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
    const VkDeviceSize stride = sizeof(VkDrawIndexedIndirectCommand);
    vk::vkCmdDrawIndexedIndirect(commandBuffer, renderer.m_gpuIndirectBuffers[frameIndex].buffer,
                                 stride * groupIndex, 1, stride);
    ++renderer.m_drawCallCount;
    renderer.m_triangleCount += mesh.indexCount / 3 * group.instanceCount;
}

void ScenePass::DrawGroup(Renderer& renderer, VkCommandBuffer commandBuffer,
                          const SceneDrawGroup& group, VkPipeline pipeline) {
    using GpuMesh = Renderer::GpuMesh;
    using GpuMaterial = Renderer::GpuMaterial;

    const GpuMesh& mesh = renderer.m_meshes[group.meshIndex];
    VkDeviceSize offset = 0;
    vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                renderer.m_meshPipelineLayout, 1, 1,
                                &renderer.m_bindlessMaterialSet, 0, nullptr);
    Renderer::MaterialPushConstants materialPush{};
    materialPush.materialIndex = group.materialIndex;
    if (renderer.m_settings.virtualTextures && renderer.m_vt.gpuReady && renderer.m_vt.valid &&
        group.materialIndex == renderer.m_vt.materialIndex) {
        materialPush.vtEnabled = 1u;
        materialPush.vtTilesX = renderer.m_vt.tilesX;
        materialPush.vtTilesY = renderer.m_vt.tilesY;
    }
    vk::vkCmdPushConstants(commandBuffer, renderer.m_meshPipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(materialPush), &materialPush);
    vk::vkCmdBindVertexBuffers(commandBuffer, 0, 1, &mesh.vertexBuffer.buffer, &offset);
    vk::vkCmdBindIndexBuffer(commandBuffer, mesh.indexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
    // firstInstance 作为实例矩阵缓冲中的起始下标。
    vk::vkCmdDrawIndexed(commandBuffer, mesh.indexCount, group.instanceCount, 0, 0,
                         group.firstInstance);
    ++renderer.m_drawCallCount;
    renderer.m_triangleCount += mesh.indexCount / 3 * group.instanceCount;
}

void ScenePass::DrawTransparent(Renderer& renderer, VkCommandBuffer commandBuffer,
                                const TransparentDraw& draw) {
    using GpuMesh = Renderer::GpuMesh;
    using GpuMaterial = Renderer::GpuMaterial;

    const GpuMesh& mesh = renderer.m_meshes[draw.meshIndex];
    VkDeviceSize offset = 0;
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                renderer.m_meshPipelineLayout, 1, 1,
                                &renderer.m_bindlessMaterialSet, 0, nullptr);
    Renderer::MaterialPushConstants materialPush{};
    materialPush.materialIndex = draw.materialIndex;
    if (renderer.m_settings.virtualTextures && renderer.m_vt.gpuReady && renderer.m_vt.valid &&
        draw.materialIndex == renderer.m_vt.materialIndex) {
        materialPush.vtEnabled = 1u;
        materialPush.vtTilesX = renderer.m_vt.tilesX;
        materialPush.vtTilesY = renderer.m_vt.tilesY;
    }
    vk::vkCmdPushConstants(commandBuffer, renderer.m_meshPipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(materialPush), &materialPush);
    vk::vkCmdBindVertexBuffers(commandBuffer, 0, 1, &mesh.vertexBuffer.buffer, &offset);
    vk::vkCmdBindIndexBuffer(commandBuffer, mesh.indexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
    vk::vkCmdDrawIndexed(commandBuffer, mesh.indexCount, 1, 0, 0, draw.instanceIndex);
    ++renderer.m_drawCallCount;
    renderer.m_triangleCount += mesh.indexCount / 3;
}

void ScenePass::RecordOcclusionDepth(Renderer& renderer, const FrameContext& context) {
    if (!renderer.m_settings.occlusionCulling || renderer.m_occlusionPipeline == VK_NULL_HANDLE ||
        renderer.m_occlusionRenderPass == VK_NULL_HANDLE) {
        return;
    }
    const uint32_t frameIndex = context.frameIndex;
    if (frameIndex >= renderer.m_occlusionFramebuffers.size() ||
        frameIndex >= renderer.m_occlusionDepthImages.size() ||
        frameIndex >= renderer.m_occlusionReadbackBuffers.size() ||
        frameIndex >= renderer.m_occlusionSlotViewProjection.size()) {
        return;
    }

    // 记录本帧深度后该槽数据才算有效，覆盖前先作废。
    renderer.m_occlusionDataValid[frameIndex] = false;

    const std::vector<SceneDrawGroup>& groups = m_groups[frameIndex];
    const VkCommandBuffer commandBuffer = context.commandBuffer;
    const VkExtent2D extent{renderer.m_occlusionWidth, renderer.m_occlusionHeight};

    VkClearValue clear{};
    clear.depthStencil.depth = 1.0f;

    VkViewport viewport{};
    viewport.width = static_cast<float>(extent.width);
    viewport.height = static_cast<float>(extent.height);
    viewport.maxDepth = 1.0f;
    VkRect2D scissor{};
    scissor.extent = extent;

    VkRenderPassBeginInfo beginInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    beginInfo.renderPass = renderer.m_occlusionRenderPass;
    beginInfo.framebuffer = renderer.m_occlusionFramebuffers[frameIndex];
    beginInfo.renderArea.extent = extent;
    beginInfo.clearValueCount = 1;
    beginInfo.pClearValues = &clear;

    vk::vkCmdBeginRenderPass(commandBuffer, &beginInfo, VK_SUBPASS_CONTENTS_INLINE);
    vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                renderer.m_meshPipelineLayout, 0, 1,
                                &renderer.m_sceneSets[frameIndex], 0, nullptr);
    vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          renderer.m_occlusionPipeline);

    // 透明物体不写深度，不参与遮挡物。
    for (const SceneDrawGroup& group : groups) {
        if (group.materialIndex >= renderer.m_materials.size() ||
            renderer.m_materials[group.materialIndex].alphaMode == 2) {
            continue;
        }
        const Renderer::GpuMesh& mesh = renderer.m_meshes[group.meshIndex];
        VkDeviceSize offset = 0;
        vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    renderer.m_meshPipelineLayout, 1, 1,
                                    &renderer.m_bindlessMaterialSet, 0, nullptr);
        Renderer::MaterialPushConstants materialPush{};
        materialPush.materialIndex = group.materialIndex;
        vk::vkCmdPushConstants(commandBuffer, renderer.m_meshPipelineLayout,
                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                               sizeof(materialPush), &materialPush);
        vk::vkCmdBindVertexBuffers(commandBuffer, 0, 1, &mesh.vertexBuffer.buffer, &offset);
        vk::vkCmdBindIndexBuffer(commandBuffer, mesh.indexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
        vk::vkCmdDrawIndexed(commandBuffer, mesh.indexCount, group.instanceCount, 0, 0,
                             group.firstInstance);
    }
    vk::vkCmdEndRenderPass(commandBuffer);

    // 渲染通道结束时深度图已处于 TRANSFER_SRC_OPTIMAL，这里补齐写入到传输读的同步。
    gpu::ImageBarrier(commandBuffer, renderer.m_occlusionDepthImages[frameIndex],
                      VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                      VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent = {extent.width, extent.height, 1};
    vk::vkCmdCopyImageToBuffer(commandBuffer, renderer.m_occlusionDepthImages[frameIndex],
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               renderer.m_occlusionReadbackBuffers[frameIndex].buffer, 1, &region);

    renderer.m_occlusionSlotViewProjection[frameIndex] = context.camera->ViewProjection();
    renderer.m_occlusionDataValid[frameIndex] = true;
}

bool ScenePass::OitActive(const Renderer& renderer, uint32_t frameIndex) const {
    return renderer.m_settings.oit && renderer.m_sampleCount == VK_SAMPLE_COUNT_1_BIT &&
           renderer.m_oitRenderPass != VK_NULL_HANDLE &&
           renderer.m_oitPipeline != VK_NULL_HANDLE &&
           renderer.m_oitResolvePipeline != VK_NULL_HANDLE &&
           frameIndex < res.oitFramebuffers.size() &&
           res.oitFramebuffers[frameIndex] != VK_NULL_HANDLE &&
           frameIndex < renderer.m_oitInputSets.size() &&
           renderer.m_oitInputSets[frameIndex] != VK_NULL_HANDLE;
}

void ScenePass::RecordOit(Renderer& renderer, const FrameContext& context) {
    const uint32_t frameIndex = context.frameIndex;
    if (!OitActive(renderer, frameIndex)) {
        return;
    }
    const std::vector<TransparentDraw>& draws = m_transparentDraws[frameIndex];
    if (draws.empty()) {
        return;
    }

    const VkCommandBuffer commandBuffer = context.commandBuffer;
    const VkExtent2D extent = renderer.m_viewportExtent;

    // 累积清 0、透射率清 1（完全透明）；HDR 与深度由渲染通道 LOAD 保留。
    VkClearValue clearValues[2]{};
    clearValues[0].color.float32[0] = 0.0f;
    clearValues[0].color.float32[1] = 0.0f;
    clearValues[0].color.float32[2] = 0.0f;
    clearValues[0].color.float32[3] = 0.0f;
    clearValues[1].color.float32[0] = 1.0f;
    clearValues[1].color.float32[1] = 1.0f;
    clearValues[1].color.float32[2] = 1.0f;
    clearValues[1].color.float32[3] = 1.0f;

    VkViewport viewport{};
    viewport.width = static_cast<float>(extent.width);
    viewport.height = static_cast<float>(extent.height);
    viewport.maxDepth = 1.0f;
    VkRect2D scissor{};
    scissor.extent = extent;

    VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    renderPassInfo.renderPass = renderer.m_oitRenderPass;
    renderPassInfo.framebuffer = res.oitFramebuffers[frameIndex];
    renderPassInfo.renderArea.extent = extent;
    renderPassInfo.clearValueCount = 2;
    renderPassInfo.pClearValues = clearValues;

    vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
    vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);

    // subpass 0：累积透明物体，深度测试复用场景深度但不写入。
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                renderer.m_meshPipelineLayout, 0, 1,
                                &renderer.m_sceneSets[frameIndex], 0, nullptr);
    vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          renderer.m_oitPipeline);
    for (const TransparentDraw& draw : draws) {
        DrawTransparent(renderer, commandBuffer, draw);
    }

    // subpass 1：全屏合成到 HDR 解决纹理。
    vk::vkCmdNextSubpass(commandBuffer, VK_SUBPASS_CONTENTS_INLINE);
    vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          renderer.m_oitResolvePipeline);
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                renderer.m_oitPipelineLayout, 0, 1,
                                &renderer.m_oitInputSets[frameIndex], 0, nullptr);
    vk::vkCmdDraw(commandBuffer, 3, 1, 0, 0);
    ++renderer.m_drawCallCount;

    vk::vkCmdEndRenderPass(commandBuffer);
}

void ScenePass::Record(Renderer& renderer, const FrameContext& context) {
    const VkCommandBuffer commandBuffer = context.commandBuffer;
    const uint32_t frameIndex = context.frameIndex;
    // OIT 开启时透明物体改走加权混合通道，不再逐个距离排序绘制。
    const bool oit = OitActive(renderer, frameIndex) && !renderer.m_settings.wireframe;

    PrepareBatches(renderer, *context.camera, frameIndex);
    // 先用本帧可见集合渲染低分辨率深度，供下一帧遮挡测试。
    RecordOcclusionDepth(renderer, context);
    const std::vector<SceneDrawGroup>& sceneGroups = m_groups[frameIndex];
    const std::vector<TransparentDraw>& transparentDraws = m_transparentDraws[frameIndex];

    // GPU-driven：不透明实例的剔除与实例数由 compute 生成，CPU 只准备输入与间接命令。
    const bool gpuDriven = renderer.m_settings.gpuDriven && renderer.GpuDrivenReady();
    if (gpuDriven) {
        PrepareGpuBatches(renderer, *context.camera, frameIndex);
        renderer.RecordGpuCull(commandBuffer, frameIndex, *context.camera,
                               m_gpuGroupCount[frameIndex], m_gpuInstanceCount[frameIndex]);
    }

    // 场景 HDR 通道
    {
        const VkExtent2D extent = renderer.m_viewportExtent;
        VkClearValue clearValues[2]{};
        clearValues[0].color.float32[0] = 0.02f;
        clearValues[0].color.float32[1] = 0.03f;
        clearValues[0].color.float32[2] = 0.05f;
        clearValues[0].color.float32[3] = 1.0f;
        clearValues[1].depthStencil.depth = 1.0f;

        VkViewport viewport{};
        viewport.width = static_cast<float>(extent.width);
        viewport.height = static_cast<float>(extent.height);
        viewport.maxDepth = 1.0f;
        VkRect2D scissor{};
        scissor.extent = extent;

        VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        renderPassInfo.renderPass = renderer.m_sceneRenderPass;
        renderPassInfo.framebuffer = res.sceneFramebuffers[frameIndex];
        renderPassInfo.renderArea.extent = extent;
        renderPassInfo.clearValueCount = 2;
        renderPassInfo.pClearValues = clearValues;

        vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
        vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
        vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);

        vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, renderer.m_skyPipeline);
        vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    renderer.m_skyPipelineLayout, 0, 1, &renderer.m_sceneSets[frameIndex],
                                    0, nullptr);
        vk::vkCmdDraw(commandBuffer, 3, 1, 0, 0);

        // 地面网格：顶点着色器按 gl_VertexIndex 程序化生成线段，无需顶点缓冲。
        if (renderer.m_settings.grid) {
            constexpr uint32_t kGridLineCount = 2 * (2 * 60 + 1);
            vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  renderer.m_gridPipeline);
            vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                        renderer.m_skyPipelineLayout, 0, 1,
                                        &renderer.m_sceneSets[frameIndex], 0, nullptr);
            vk::vkCmdDraw(commandBuffer, kGridLineCount * 2, 1, 0, 0);
        }

        vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    renderer.m_meshPipelineLayout, 0, 1, &renderer.m_sceneSets[frameIndex],
                                    0, nullptr);

        // 不透明 / Alpha Mask
        if (gpuDriven) {
            for (uint32_t g = 0; g < m_gpuGroupCount[frameIndex]; ++g) {
                const SceneDrawGroup& group = m_gpuGroups[frameIndex][g];
                VkPipeline pipeline = renderer.m_wireframePipeline;
                if (!renderer.m_settings.wireframe) {
                    pipeline = renderer.m_materials[group.materialIndex].doubleSided
                                   ? renderer.m_meshDoubleSidedPipeline
                                   : renderer.m_meshPipeline;
                }
                DrawGroupIndirect(renderer, commandBuffer, group, pipeline, g, frameIndex);
            }
        } else {
            for (const SceneDrawGroup& group : sceneGroups) {
                if (renderer.m_materials[group.materialIndex].alphaMode == 2) {
                    continue;
                }
                VkPipeline pipeline = renderer.m_wireframePipeline;
                if (!renderer.m_settings.wireframe) {
                    pipeline = renderer.m_materials[group.materialIndex].doubleSided
                                   ? renderer.m_meshDoubleSidedPipeline
                                   : renderer.m_meshPipeline;
                }
                DrawGroup(renderer, commandBuffer, group, pipeline);
            }
        }

        // Alpha 混合（关闭深度写入）：按相机距离从远到近逐个绘制，保证混合顺序正确。
        // 开启 OIT 后该列表改由加权混合通道处理。
        if (!renderer.m_settings.wireframe && !oit) {
            vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  renderer.m_transparentPipeline);
            for (const TransparentDraw& draw : transparentDraws) {
                DrawTransparent(renderer, commandBuffer, draw);
            }
        }
        vk::vkCmdEndRenderPass(commandBuffer);
    }

    if (oit) {
        RecordOit(renderer, context);
    }
}

void ScenePass::RecordGBuffer(Renderer& renderer, const FrameContext& context) {
    const VkCommandBuffer commandBuffer = context.commandBuffer;
    const uint32_t frameIndex = context.frameIndex;

    PrepareBatches(renderer, *context.camera, frameIndex);
    RecordOcclusionDepth(renderer, context);
    const std::vector<SceneDrawGroup>& sceneGroups = m_groups[frameIndex];
    if (frameIndex >= renderer.m_deferredPass.res.gbufferFramebuffers.size()) {
        return;
    }

    // GPU-driven：G-Buffer 与主通道共用同一套剔除结果。
    const bool gpuDriven = renderer.m_settings.gpuDriven && renderer.GpuDrivenReady();
    if (gpuDriven) {
        PrepareGpuBatches(renderer, *context.camera, frameIndex);
        renderer.RecordGpuCull(commandBuffer, frameIndex, *context.camera,
                               m_gpuGroupCount[frameIndex], m_gpuInstanceCount[frameIndex]);
    }

    const VkExtent2D extent = renderer.m_viewportExtent;
    VkClearValue clearValues[6]{};
    clearValues[5].depthStencil.depth = 1.0f;

    VkViewport viewport{};
    viewport.width = static_cast<float>(extent.width);
    viewport.height = static_cast<float>(extent.height);
    viewport.maxDepth = 1.0f;
    VkRect2D scissor{};
    scissor.extent = extent;

    VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    renderPassInfo.renderPass = renderer.m_gbufferRenderPass;
    renderPassInfo.framebuffer = renderer.m_deferredPass.res.gbufferFramebuffers[frameIndex];
    renderPassInfo.renderArea.extent = extent;
    renderPassInfo.clearValueCount = 6;
    renderPassInfo.pClearValues = clearValues;

    vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
    vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                renderer.m_meshPipelineLayout, 0, 1, &renderer.m_sceneSets[frameIndex],
                                0, nullptr);

    // 只写不透明 / Alpha Mask，透明物体留到光照之后的前向叠加。
    if (gpuDriven) {
        for (uint32_t g = 0; g < m_gpuGroupCount[frameIndex]; ++g) {
            const SceneDrawGroup& group = m_gpuGroups[frameIndex][g];
            VkPipeline pipeline = renderer.m_materials[group.materialIndex].doubleSided
                                      ? renderer.m_gbufferDoubleSidedPipeline
                                      : renderer.m_gbufferPipeline;
            DrawGroupIndirect(renderer, commandBuffer, group, pipeline, g, frameIndex);
        }
    } else {
        for (const SceneDrawGroup& group : sceneGroups) {
            if (renderer.m_materials[group.materialIndex].alphaMode == 2) {
                continue;
            }
            VkPipeline pipeline = renderer.m_materials[group.materialIndex].doubleSided
                                      ? renderer.m_gbufferDoubleSidedPipeline
                                      : renderer.m_gbufferPipeline;
            DrawGroup(renderer, commandBuffer, group, pipeline);
        }
    }
    vk::vkCmdEndRenderPass(commandBuffer);
}

void Renderer::RecordDecals(VkCommandBuffer commandBuffer, uint32_t frameIndex) {
    if (m_decalPipeline == VK_NULL_HANDLE || frameIndex >= m_decalFramebuffers.size() ||
        frameIndex >= m_decalSets.size() || m_decalSets[frameIndex] == VK_NULL_HANDLE) {
        return;
    }

    const VkExtent2D extent = m_viewportExtent;
    VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    renderPassInfo.renderPass = m_decalRenderPass;
    renderPassInfo.framebuffer = m_decalFramebuffers[frameIndex];
    renderPassInfo.renderArea.extent = extent;
    vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport viewport{};
    viewport.width = static_cast<float>(extent.width);
    viewport.height = static_cast<float>(extent.height);
    viewport.maxDepth = 1.0f;
    VkRect2D scissor{};
    scissor.extent = extent;
    vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);

    vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_decalPipeline);
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                m_decalPipelineLayout, 0, 1, &m_sceneSets[frameIndex], 0, nullptr);
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                m_decalPipelineLayout, 2, 1, &m_decalSets[frameIndex], 0, nullptr);

    for (size_t i = 0; i < m_drawInstances.size(); ++i) {
        const SceneObjectDesc& object = m_drawInstances[i];
        if (!object.decal || !object.visible || object.materialIndex >= m_materials.size()) {
            continue;
        }
        const glm::mat4 model = WorldTransform(i);
        if (glm::determinant(model) == 0.0f) {
            continue;
        }
        DecalPushConstants push{};
        push.model = model;
        push.materialIndex = object.materialIndex;
        vk::vkCmdPushConstants(commandBuffer, m_decalPipelineLayout,
                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                               sizeof(push), &push);
        vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    m_decalPipelineLayout, 1, 1, &m_bindlessMaterialSet, 0,
                                    nullptr);
        vk::vkCmdDraw(commandBuffer, 36, 1, 0, 0);
        ++m_drawCallCount;
    }

    vk::vkCmdEndRenderPass(commandBuffer);
}

void ScenePass::RecordReflection(Renderer& renderer, const FrameContext& context) {
    if (!renderer.m_settings.planarReflection || renderer.m_reflectionPipeline == VK_NULL_HANDLE) {
        return;
    }
    const uint32_t frameIndex = context.frameIndex;
    if (frameIndex >= renderer.m_planarReflectionFramebuffers.size() ||
        frameIndex >= renderer.m_reflectionSceneSets.size() ||
        renderer.m_reflectionSceneSets[frameIndex] == VK_NULL_HANDLE) {
        return;
    }

    // 复用主相机的剔除 / 合批结果与实例矩阵缓冲，只切换到镜像相机的视图投影。
    PrepareBatches(renderer, *context.camera, frameIndex);
    const std::vector<SceneDrawGroup>& groups = m_groups[frameIndex];

    const VkExtent2D extent = renderer.m_viewportExtent;
    const VkExtent2D halfExtent = {std::max(1u, extent.width / 2),
                                   std::max(1u, extent.height / 2)};

    VkClearValue clearValues[2]{};
    clearValues[0].color.float32[0] = 0.02f;
    clearValues[0].color.float32[1] = 0.03f;
    clearValues[0].color.float32[2] = 0.05f;
    clearValues[0].color.float32[3] = 1.0f;
    clearValues[1].depthStencil.depth = 1.0f;

    VkViewport viewport{};
    viewport.width = static_cast<float>(halfExtent.width);
    viewport.height = static_cast<float>(halfExtent.height);
    viewport.maxDepth = 1.0f;
    VkRect2D scissor{};
    scissor.extent = halfExtent;

    const VkCommandBuffer commandBuffer = context.commandBuffer;
    VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    renderPassInfo.renderPass = renderer.m_reflectionRenderPass;
    renderPassInfo.framebuffer = renderer.m_planarReflectionFramebuffers[frameIndex];
    renderPassInfo.renderArea.extent = halfExtent;
    renderPassInfo.clearValueCount = 2;
    renderPassInfo.pClearValues = clearValues;

    vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
    vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
    vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          renderer.m_reflectionPipeline);
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                renderer.m_meshPipelineLayout, 0, 1,
                                &renderer.m_reflectionSceneSets[frameIndex], 0, nullptr);

    // 镜像相机看到的天空：先铺满背景，倒影里也会出现天空而不是清屏色。
    if (renderer.m_reflectionSkyPipeline != VK_NULL_HANDLE) {
        vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              renderer.m_reflectionSkyPipeline);
        vk::vkCmdDraw(commandBuffer, 3, 1, 0, 0);
    }

    // 只画不透明 / Alpha Mask，并跳过镜面本身：否则从镜面下方看过去会被地板遮满。
    for (const SceneDrawGroup& group : groups) {
        if (group.materialIndex >= renderer.m_materials.size()) {
            continue;
        }
        const Renderer::GpuMaterial& material = renderer.m_materials[group.materialIndex];
        if (material.alphaMode == 2 || material.params.planarReflection) {
            continue;
        }
        DrawGroup(renderer, commandBuffer, group, renderer.m_reflectionPipeline);
    }
    vk::vkCmdEndRenderPass(commandBuffer);
}

void ScenePass::RecordOverlay(Renderer& renderer, const FrameContext& context) {
    const VkCommandBuffer commandBuffer = context.commandBuffer;
    const uint32_t frameIndex = context.frameIndex;
    const bool oit = OitActive(renderer, frameIndex) && !renderer.m_settings.wireframe;

    const std::vector<TransparentDraw>& transparentDraws = m_transparentDraws[frameIndex];
    if (transparentDraws.empty() && !renderer.m_settings.grid) {
        return;
    }
    if (frameIndex >= renderer.m_deferredPass.res.overlayFramebuffers.size()) {
        return;
    }

    const VkExtent2D extent = renderer.m_viewportExtent;
    VkViewport viewport{};
    viewport.width = static_cast<float>(extent.width);
    viewport.height = static_cast<float>(extent.height);
    viewport.maxDepth = 1.0f;
    VkRect2D scissor{};
    scissor.extent = extent;

    VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    renderPassInfo.renderPass = renderer.m_deferredOverlayRenderPass;
    renderPassInfo.framebuffer = renderer.m_deferredPass.res.overlayFramebuffers[frameIndex];
    renderPassInfo.renderArea.extent = extent;
    renderPassInfo.clearValueCount = 0;
    renderPassInfo.pClearValues = nullptr;

    vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
    vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);

    // 延迟模式下网格画在光照结果之上，但受 G-Buffer 深度约束。
    if (renderer.m_settings.grid) {
        constexpr uint32_t kGridLineCount = 2 * (2 * 60 + 1);
        vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              renderer.m_deferredGridPipeline);
        vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    renderer.m_skyPipelineLayout, 0, 1,
                                    &renderer.m_sceneSets[frameIndex], 0, nullptr);
        vk::vkCmdDraw(commandBuffer, kGridLineCount * 2, 1, 0, 0);
    }

    if (!transparentDraws.empty() && !oit) {
        vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    renderer.m_meshPipelineLayout, 0, 1,
                                    &renderer.m_sceneSets[frameIndex], 0, nullptr);
        vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              renderer.m_deferredTransparentPipeline);
        for (const TransparentDraw& draw : transparentDraws) {
            DrawTransparent(renderer, commandBuffer, draw);
        }
    }
    vk::vkCmdEndRenderPass(commandBuffer);

    if (oit) {
        RecordOit(renderer, context);
    }
}

} // namespace vke
