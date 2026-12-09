#include "renderer/passes/ShadowPass.h"

#include "renderer/Renderer.h"

#include "core/Camera.h"

#include <algorithm>

namespace vke {

uint64_t ShadowPass::ComputeSignature(const Renderer& renderer, uint32_t cascade) const {
    using SceneObjectDesc = Renderer::SceneObjectDesc;

    // FNV-1a：对影响该级联阴影贴图内容的状态做顺序无关键哈希。
    uint64_t hash = 1469598103934665603ull;
    auto mix = [&hash](const void* data, size_t size) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) {
            hash ^= static_cast<uint64_t>(bytes[i]);
            hash *= 1099511628211ull;
        }
    };

    mix(&res.lightViewProjection[cascade], sizeof(glm::mat4));
    mix(&renderer.m_settings.lightDirection, sizeof(renderer.m_settings.lightDirection));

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
        mix(&instance.parent, sizeof(instance.parent));
        // Alpha Mask 的编辑器改动（镂空开关 / 阈值）也会改变阴影贴图内容，
        // 必须纳入签名，否则阴影会保留旧形状直到其它状态变化。
        if (instance.materialIndex < renderer.m_materials.size()) {
            const auto& material = renderer.m_materials[instance.materialIndex];
            mix(&material.params.alphaMode, sizeof(material.params.alphaMode));
            mix(&material.params.alphaCutoff, sizeof(material.params.alphaCutoff));
            mix(&material.params.doubleSided, sizeof(material.params.doubleSided));
        }
    }
    return hash;
}

void ShadowPass::Record(Renderer& renderer, const FrameContext& context) {
    using GpuMesh = Renderer::GpuMesh;
    using GpuLight = Renderer::GpuLight;
    using SceneObjectDesc = Renderer::SceneObjectDesc;
    using ShadowPushConstants = Renderer::ShadowPushConstants;
    constexpr uint32_t kCascadeCount = Renderer::kCascadeCount;
    constexpr uint32_t kMaxInstances = Renderer::kMaxInstances;
    constexpr uint32_t kMaxLights = Renderer::kMaxLights;
    constexpr uint32_t kShadowSize = Renderer::kShadowSize;
    constexpr uint32_t kLightShadowSize = Renderer::kLightShadowSize;
    constexpr uint32_t kMaxLightShadowLayers = Renderer::kMaxLightShadowLayers;
    constexpr uint32_t kMaxLightShadowInstances = Renderer::kMaxLightShadowInstances;

    const VkCommandBuffer commandBuffer = context.commandBuffer;
    const uint32_t frameIndex = context.frameIndex;

    // 级联阴影通道：逐级联检查签名，只重绘发生变化的级联；投射者按网格实例化绘制。
    VkClearValue shadowClear{};
    shadowClear.depthStencil.depth = 1.0f;
    shadowClear.depthStencil.stencil = 0;

    glm::mat4* shadowMatrices = (frameIndex < res.shadowInstanceMapped.size())
                                    ? static_cast<glm::mat4*>(res.shadowInstanceMapped[frameIndex])
                                    : nullptr;

    // 统一阴影绘制：按给定光源矩阵剔除/分组投射者并绘制到目标帧缓冲。
    auto renderShadowView = [&](const glm::mat4& viewProjection, uint32_t matrixIndex,
                                VkFramebuffer framebuffer, uint32_t regionBase,
                                uint32_t maxInstances, int passMode, uint32_t shadowSize) {
        renderer.CullShadowCasters(viewProjection, m_casters);

        m_groups.clear();
        glm::mat4* region = shadowMatrices != nullptr ? shadowMatrices + regionBase : nullptr;
        if (region != nullptr) {
            std::sort(m_casters.begin(), m_casters.end(), [&renderer](uint32_t a, uint32_t b) {
                const SceneObjectDesc& left = renderer.m_drawInstances[a];
                const SceneObjectDesc& right = renderer.m_drawInstances[b];
                if (left.meshIndex != right.meshIndex) {
                    return left.meshIndex < right.meshIndex;
                }
                return left.materialIndex < right.materialIndex;
            });
            uint32_t written = 0;
            for (uint32_t instanceIndex : m_casters) {
                if (written >= maxInstances) {
                    break;
                }
                const SceneObjectDesc& instance = renderer.m_drawInstances[instanceIndex];
                if (m_groups.empty() || m_groups.back().meshIndex != instance.meshIndex ||
                    m_groups.back().materialIndex != instance.materialIndex) {
                    m_groups.push_back({instance.meshIndex, instance.materialIndex, written, 0});
                }
                ++m_groups.back().instanceCount;
                region[written++] = renderer.WorldTransform(instanceIndex);
            }
        }

        VkViewport viewport{};
        viewport.width = static_cast<float>(shadowSize);
        viewport.height = static_cast<float>(shadowSize);
        viewport.maxDepth = 1.0f;
        VkRect2D scissor{};
        scissor.extent = {shadowSize, shadowSize};

        VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        renderPassInfo.renderPass = renderer.m_shadowRenderPass;
        renderPassInfo.framebuffer = framebuffer;
        renderPassInfo.renderArea.extent = {shadowSize, shadowSize};
        renderPassInfo.clearValueCount = 1;
        renderPassInfo.pClearValues = &shadowClear;

        vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
        vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, renderer.m_shadowPipeline);
        vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
        vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
        VkDescriptorSet shadowSets[2] = {renderer.m_sceneSets[frameIndex],
                                         renderer.m_shadowInstanceSets[frameIndex]};
        vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    renderer.m_shadowPipelineLayout, 0, 2, shadowSets, 0, nullptr);

        ShadowPushConstants push{};
        push.mode = glm::ivec4(passMode, static_cast<int>(matrixIndex), 0, 0);

        for (const SceneDrawGroup& group : m_groups) {
            const GpuMesh& mesh = renderer.m_meshes[group.meshIndex];
            if (group.materialIndex < renderer.m_materials.size()) {
                // Bindless 材质：绑定一次全局描述符集，逐绘制推入材质下标。
                vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                            renderer.m_shadowPipelineLayout, 2, 1,
                                            &renderer.m_bindlessMaterialSet, 0, nullptr);
                push.materialIndex = group.materialIndex;
            }
            vk::vkCmdPushConstants(commandBuffer, renderer.m_shadowPipelineLayout,
                                   VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                   static_cast<uint32_t>(sizeof(ShadowPushConstants)), &push);
            VkDeviceSize offset = 0;
            vk::vkCmdBindVertexBuffers(commandBuffer, 0, 1, &mesh.vertexBuffer.buffer, &offset);
            vk::vkCmdBindIndexBuffer(commandBuffer, mesh.indexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
            vk::vkCmdDrawIndexed(commandBuffer, mesh.indexCount, group.instanceCount, 0, 0,
                                 regionBase + group.firstInstance);
        }
        vk::vkCmdEndRenderPass(commandBuffer);
    };

    for (uint32_t cascade = 0; cascade < kCascadeCount; ++cascade) {
        const uint64_t cascadeSignature = ComputeSignature(renderer, cascade);
        if (m_cascadeValid[frameIndex][cascade] &&
            cascadeSignature == m_cascadeSignatures[frameIndex][cascade]) {
            continue;
        }
        m_cascadeSignatures[frameIndex][cascade] = cascadeSignature;
        m_cascadeValid[frameIndex][cascade] = true;

        renderShadowView(res.lightViewProjection[cascade], cascade,
                         res.shadowFramebuffers[frameIndex * kCascadeCount + cascade],
                         cascade * kMaxInstances, kMaxInstances, 0, kShadowSize);
    }

    // 聚光/点光阴影：聚光一层、点光六层；每帧重新绘制（光源可移动）。
    if (renderer.m_settings.shadows && renderer.m_settings.lightShadows &&
        !res.lightShadowFramebuffers.empty() &&
        frameIndex < res.lightShadowMatrixMapped.size() &&
        res.lightShadowMatrixMapped[frameIndex] != nullptr &&
        frameIndex < renderer.m_lightMapped.size() && renderer.m_lightMapped[frameIndex] != nullptr) {
        const GpuLight* gpuLights = static_cast<const GpuLight*>(renderer.m_lightMapped[frameIndex]);
        const glm::mat4* lightMatrices =
            static_cast<const glm::mat4*>(res.lightShadowMatrixMapped[frameIndex]);
        const uint32_t lightShadowInstanceBase = kCascadeCount * kMaxInstances;
        const uint32_t lightCount = std::min(static_cast<uint32_t>(renderer.m_lights.size()),
                                             static_cast<uint32_t>(kMaxLights));
        for (uint32_t lightIndex = 0; lightIndex < lightCount; ++lightIndex) {
            const int layerStart = static_cast<int>(gpuLights[lightIndex].params.y + 0.5f);
            const int faceCount = static_cast<int>(gpuLights[lightIndex].params.z + 0.5f);
            if (layerStart < 0 || faceCount <= 0) {
                continue;
            }
            for (int face = 0; face < faceCount; ++face) {
                const uint32_t matrixIndex = static_cast<uint32_t>(layerStart * 6 + face);
                const uint32_t imageLayer = static_cast<uint32_t>(layerStart + face);
                if (imageLayer >= kMaxLightShadowLayers) {
                    break;
                }
                renderShadowView(
                    lightMatrices[matrixIndex], matrixIndex,
                    res.lightShadowFramebuffers[frameIndex * kMaxLightShadowLayers + imageLayer],
                    lightShadowInstanceBase + imageLayer * kMaxLightShadowInstances,
                    kMaxLightShadowInstances, 1, kLightShadowSize);
            }
        }
    }
}

} // namespace vke
