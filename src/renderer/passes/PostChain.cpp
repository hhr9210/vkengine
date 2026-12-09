#include "renderer/passes/PostChain.h"

#include "core/Camera.h"
#include "renderer/Renderer.h"
#include "renderer/gpu/GpuImageUtils.h"

#include <algorithm>

namespace vke {
namespace {

// 颜色附件刚写完就被后续通道采样时，必须显式同步写入可见性；
// 否则可能读到该 RT 上一帧的旧内容，表现为屏幕空间残影。
void BarrierColorToShaderRead(VkCommandBuffer commandBuffer, VkImage image) {
    gpu::ImageBarrier(commandBuffer, image, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

// 深度附件写入 → 片元着色器采样（SSAO / SSR / SSGI / TAA 重投影）。
void BarrierDepthToShaderRead(VkCommandBuffer commandBuffer, VkImage image) {
    gpu::ImageBarrier(commandBuffer, image, VK_IMAGE_ASPECT_DEPTH_BIT,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

} // namespace

void PostChain::RecordLuminance(Renderer& renderer, const FrameContext& context) {
    constexpr uint32_t kLuminanceSize = Renderer::kLuminanceSize;

    const VkCommandBuffer commandBuffer = context.commandBuffer;
    const uint32_t frameIndex = context.frameIndex;

    // 场景 HDR / 深度刚作为附件写入，先对后续所有屏幕空间采样做可见性同步；
    // 否则自动曝光、SSAO/SSR/SSGI 可能读到上一帧残留，形成残影。
    if (frameIndex < renderer.m_scenePass.res.hdrResolveImages.size()) {
        BarrierColorToShaderRead(commandBuffer,
                                 renderer.m_scenePass.res.hdrResolveImages[frameIndex]);
    }
    if (frameIndex < renderer.m_scenePass.res.depthImages.size()) {
        BarrierDepthToShaderRead(commandBuffer, renderer.m_scenePass.res.depthImages[frameIndex]);
    }
    if (frameIndex < res.luminanceFramebuffers.size() &&
        res.luminanceFramebuffers[frameIndex] != VK_NULL_HANDLE) {
        VkClearValue clear{};
        clear.color.float32[0] = 0.0f;

        VkViewport viewport{};
        viewport.width = static_cast<float>(kLuminanceSize);
        viewport.height = static_cast<float>(kLuminanceSize);
        viewport.maxDepth = 1.0f;
        VkRect2D scissor{};
        scissor.extent = {kLuminanceSize, kLuminanceSize};

        VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        renderPassInfo.renderPass = renderer.m_luminanceRenderPass;
        renderPassInfo.framebuffer = res.luminanceFramebuffers[frameIndex];
        renderPassInfo.renderArea.extent = {kLuminanceSize, kLuminanceSize};
        renderPassInfo.clearValueCount = 1;
        renderPassInfo.pClearValues = &clear;

        vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
        vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
        vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
        vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              renderer.m_luminancePipeline);
        vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    renderer.m_tonemapPipelineLayout, 0, 1,
                                    &renderer.m_tonemapSets[frameIndex], 0, nullptr);
        vk::vkCmdDraw(commandBuffer, 3, 1, 0, 0);
        vk::vkCmdEndRenderPass(commandBuffer);

        // 渲染通道结束布局为 TRANSFER_SRC，先确保写入对传输操作可见。
        gpu::ImageBarrier(commandBuffer, res.luminanceImages[frameIndex],
                          VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT);

        gpu::ImageBarrier(commandBuffer, res.exposureImages[frameIndex],
                          VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

        VkImageBlit blit{};
        blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.layerCount = 1;
        blit.srcOffsets[1] = {static_cast<int32_t>(kLuminanceSize),
                              static_cast<int32_t>(kLuminanceSize), 1};
        blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.dstSubresource.layerCount = 1;
        blit.dstOffsets[1] = {1, 1, 1};
        vk::vkCmdBlitImage(commandBuffer, res.luminanceImages[frameIndex],
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           res.exposureImages[frameIndex],
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

        gpu::ImageBarrier(commandBuffer, res.exposureImages[frameIndex],
                          VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT);

        VkBufferImageCopy copy{};
        copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copy.imageSubresource.layerCount = 1;
        copy.imageExtent = {1, 1, 1};
        vk::vkCmdCopyImageToBuffer(commandBuffer, res.exposureImages[frameIndex],
                                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   res.exposureReadbackBuffers[frameIndex].buffer, 1, &copy);

        VkBufferMemoryBarrier hostBarrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        hostBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        hostBarrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        hostBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        hostBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        hostBarrier.buffer = res.exposureReadbackBuffers[frameIndex].buffer;
        hostBarrier.size = VK_WHOLE_SIZE;
        vk::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &hostBarrier, 0,
                                 nullptr);
    }
}

void PostChain::RecordSsr(Renderer& renderer, const FrameContext& context) {
    using SsrPushConstants = Renderer::SsrPushConstants;

    const VkCommandBuffer commandBuffer = context.commandBuffer;
    const uint32_t frameIndex = context.frameIndex;

    // SSR：半分辨率屏幕空间反射。MSAA 深度不可采样时仅清空输出。
    const VkExtent2D extent = renderer.m_viewportExtent;
    const VkExtent2D ssrExtent = {std::max(1u, extent.width / 2), std::max(1u, extent.height / 2)};

    VkClearValue clear{};
    clear.color.float32[3] = 0.0f;

    VkViewport viewport{};
    viewport.width = static_cast<float>(ssrExtent.width);
    viewport.height = static_cast<float>(ssrExtent.height);
    viewport.maxDepth = 1.0f;
    VkRect2D scissor{};
    scissor.extent = ssrExtent;

    VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    renderPassInfo.renderPass = renderer.m_postRenderPass;
    renderPassInfo.framebuffer = res.ssrFramebuffers[frameIndex];
    renderPassInfo.renderArea.extent = ssrExtent;
    renderPassInfo.clearValueCount = 1;
    renderPassInfo.pClearValues = &clear;

    vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
    vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
    vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, renderer.m_ssrPipeline);
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                renderer.m_ssrPipelineLayout, 0, 1, &renderer.m_ssrSets[frameIndex],
                                0, nullptr);

    SsrPushConstants ssrPush{};
    const bool ssrValid = renderer.m_settings.ssr && renderer.m_sampleCount == VK_SAMPLE_COUNT_1_BIT;
    ssrPush.strength = ssrValid ? 1.0f : 0.0f;
    ssrPush.maxDistance = 40.0f;
    ssrPush.thickness = 0.4f;
    // 延迟模式直接用 G-Buffer 法线 / 粗糙度，前向模式从深度求导重建。
    ssrPush.useGBufferNormal = renderer.m_deferredActive ? 1.0f : 0.0f;
    vk::vkCmdPushConstants(commandBuffer, renderer.m_ssrPipelineLayout,
                           VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           static_cast<uint32_t>(sizeof(SsrPushConstants)), &ssrPush);
    vk::vkCmdDraw(commandBuffer, 3, 1, 0, 0);
    vk::vkCmdEndRenderPass(commandBuffer);

    // 反射纹理随后由色调映射采样，先同步颜色写入。
    if (frameIndex < res.ssrTextures.size()) {
        BarrierColorToShaderRead(commandBuffer, res.ssrTextures[frameIndex].image);
    }
}

void PostChain::RecordSsgi(Renderer& renderer, const FrameContext& context) {
    using SsgiPushConstants = Renderer::SsgiPushConstants;

    const VkCommandBuffer commandBuffer = context.commandBuffer;
    const uint32_t frameIndex = context.frameIndex;

    // SSGI：半分辨率屏幕空间间接光。MSAA 深度不可采样时仅清空输出。
    const VkExtent2D extent = renderer.m_viewportExtent;
    const VkExtent2D giExtent = {std::max(1u, extent.width / 2), std::max(1u, extent.height / 2)};

    VkClearValue clear{};
    clear.color.float32[3] = 0.0f;

    VkViewport viewport{};
    viewport.width = static_cast<float>(giExtent.width);
    viewport.height = static_cast<float>(giExtent.height);
    viewport.maxDepth = 1.0f;
    VkRect2D scissor{};
    scissor.extent = giExtent;

    VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    renderPassInfo.renderPass = renderer.m_postRenderPass;
    renderPassInfo.framebuffer = res.ssgiFramebuffers[frameIndex];
    renderPassInfo.renderArea.extent = giExtent;
    renderPassInfo.clearValueCount = 1;
    renderPassInfo.pClearValues = &clear;

    vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
    vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
    vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, renderer.m_ssgiPipeline);
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                renderer.m_ssgiPipelineLayout, 0, 1,
                                &renderer.m_ssgiSets[frameIndex], 0, nullptr);

    SsgiPushConstants push{};
    const bool ssgiValid =
        renderer.m_settings.ssgi && renderer.m_sampleCount == VK_SAMPLE_COUNT_1_BIT;
    push.strength = ssgiValid ? 1.0f : 0.0f;
    push.maxDistance = renderer.m_settings.ssgiRadius;
    push.thickness = 0.4f;
    // 延迟模式读取 G-Buffer 法线与反照率；前向模式从深度求导并忽略反照率。
    push.useGBuffer = renderer.m_deferredActive ? 1.0f : 0.0f;
    vk::vkCmdPushConstants(commandBuffer, renderer.m_ssgiPipelineLayout,
                           VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           static_cast<uint32_t>(sizeof(SsgiPushConstants)), &push);
    vk::vkCmdDraw(commandBuffer, 3, 1, 0, 0);
    vk::vkCmdEndRenderPass(commandBuffer);

    // 间接光纹理随后由色调映射采样。
    if (frameIndex < res.ssgiTextures.size()) {
        BarrierColorToShaderRead(commandBuffer, res.ssgiTextures[frameIndex].image);
    }
}

void PostChain::RecordSsao(Renderer& renderer, const FrameContext& context) {
    using SsaoPushConstants = Renderer::SsaoPushConstants;

    const VkCommandBuffer commandBuffer = context.commandBuffer;
    const uint32_t frameIndex = context.frameIndex;

    // SSAO：深度重建法线 → 半球采样 → 模糊
    const VkExtent2D extent = renderer.m_viewportExtent;
    const VkExtent2D aoExtent = {std::max(1u, extent.width / 2), std::max(1u, extent.height / 2)};

    VkViewport viewport{};
    viewport.width = static_cast<float>(aoExtent.width);
    viewport.height = static_cast<float>(aoExtent.height);
    viewport.maxDepth = 1.0f;
    VkRect2D scissor{};
    scissor.extent = aoExtent;

    SsaoPushConstants push{};
    push.params = glm::vec4(renderer.m_settings.ssaoRadius, 0.02f,
                            renderer.m_settings.ssao ? renderer.m_settings.ssaoStrength : 0.0f,
                            0.0f);
    push.flags = glm::vec4(renderer.m_deferredActive ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
    push.aoInfo = glm::vec4(static_cast<float>(aoExtent.width),
                            static_cast<float>(aoExtent.height), 0.0f, 0.0f);

    VkFramebuffer framebuffers[2] = {res.aoFramebuffers[frameIndex],
                                     res.aoBlurFramebuffers[frameIndex]};
    VkPipeline pipelines[2] = {renderer.m_ssaoPipeline, renderer.m_ssaoBlurPipeline};
    for (uint32_t pass = 0; pass < 2; ++pass) {
        VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        renderPassInfo.renderPass = renderer.m_postRenderPass;
        renderPassInfo.framebuffer = framebuffers[pass];
        renderPassInfo.renderArea.extent = aoExtent;

        vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
        vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
        vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
        vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[pass]);
        vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    renderer.m_ssaoPipelineLayout, 0, 1,
                                    &renderer.m_ssaoSets[frameIndex], 0, nullptr);
        vk::vkCmdPushConstants(commandBuffer, renderer.m_ssaoPipelineLayout,
                               VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                               static_cast<uint32_t>(sizeof(SsaoPushConstants)), &push);
        vk::vkCmdDraw(commandBuffer, 3, 1, 0, 0);
        vk::vkCmdEndRenderPass(commandBuffer);

        // 第一步结果会被模糊通道采样，模糊结果再被色调映射采样。
        if (frameIndex < res.aoTextures.size() && frameIndex < res.aoBlurTextures.size()) {
            BarrierColorToShaderRead(commandBuffer,
                                     pass == 0 ? res.aoTextures[frameIndex].image
                                               : res.aoBlurTextures[frameIndex].image);
        }
    }
}

void PostChain::RecordBloom(Renderer& renderer, const FrameContext& context) {
    using BloomPushConstants = Renderer::BloomPushConstants;

    const VkCommandBuffer commandBuffer = context.commandBuffer;
    const uint32_t frameIndex = context.frameIndex;

    // Bloom：亮部提取 → 两级降采样 → 逐级上采样叠加
    const VkExtent2D extent = renderer.m_viewportExtent;
    const VkExtent2D halfExtent = {std::max(1u, extent.width / 2),
                                   std::max(1u, extent.height / 2)};
    const VkExtent2D quarterExtent = {std::max(1u, halfExtent.width / 2),
                                      std::max(1u, halfExtent.height / 2)};
    const VkExtent2D eighthExtent = {std::max(1u, quarterExtent.width / 2),
                                     std::max(1u, quarterExtent.height / 2)};

    auto texelSize = [](VkExtent2D size) {
        return glm::vec2(1.0f / static_cast<float>(size.width),
                         1.0f / static_cast<float>(size.height));
    };

    struct BloomStage {
        VkRenderPass renderPass;
        VkFramebuffer framebuffer;
        VkExtent2D extent;
        VkPipeline pipeline;
        VkDescriptorSet descriptorSet;
        VkImage image; // 本通道写入的目标，供后续通道采样
        BloomPushConstants push;
    };

    BloomPushConstants brightPush{};
    brightPush.threshold = renderer.m_settings.bloomThreshold;

    // 场景 HDR 刚作为颜色附件写入（前向）或由延迟光照写入，先同步到着色器读取，
    // 否则亮部提取可能读到未完成的像素，导致 Bloom 闪烁。
    gpu::ImageBarrier(commandBuffer, renderer.m_scenePass.res.hdrResolveImages[frameIndex],
                      VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    BloomPushConstants down1Push{};
    down1Push.direction = texelSize(halfExtent);
    BloomPushConstants down2Push{};
    down2Push.direction = texelSize(quarterExtent);
    BloomPushConstants up1Push{};
    up1Push.direction = texelSize(eighthExtent);
    up1Push.padding = 0.5f;
    BloomPushConstants up2Push{};
    up2Push.direction = texelSize(quarterExtent);
    up2Push.padding = 0.5f;

    BloomStage passes[5] = {
        {renderer.m_postRenderPass, res.brightFramebuffers[frameIndex], halfExtent,
         renderer.m_brightPipeline, renderer.m_brightInputSets[frameIndex],
         res.brightTextures[frameIndex].image, brightPush},
        {renderer.m_postRenderPass, res.bloomDown1Framebuffers[frameIndex], quarterExtent,
         renderer.m_bloomDownPipeline, renderer.m_bloomDown1InputSets[frameIndex],
         res.bloomDown1Textures[frameIndex].image, down1Push},
        {renderer.m_postRenderPass, res.bloomDown2Framebuffers[frameIndex], eighthExtent,
         renderer.m_bloomDownPipeline, renderer.m_bloomDown2InputSets[frameIndex],
         res.bloomDown2Textures[frameIndex].image, down2Push},
        {renderer.m_bloomUpRenderPass, res.bloomUpDown1Framebuffers[frameIndex], quarterExtent,
         renderer.m_bloomUpPipeline, renderer.m_bloomUp1InputSets[frameIndex],
         res.bloomDown1Textures[frameIndex].image, up1Push},
        {renderer.m_bloomUpRenderPass, res.bloomUpBrightFramebuffers[frameIndex], halfExtent,
         renderer.m_bloomUpPipeline, renderer.m_bloomDown2InputSets[frameIndex],
         res.brightTextures[frameIndex].image, up2Push}};

    for (const BloomStage& pass : passes) {
        VkViewport viewport{};
        viewport.width = static_cast<float>(pass.extent.width);
        viewport.height = static_cast<float>(pass.extent.height);
        viewport.maxDepth = 1.0f;
        VkRect2D scissor{};
        scissor.extent = pass.extent;

        VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        renderPassInfo.renderPass = pass.renderPass;
        renderPassInfo.framebuffer = pass.framebuffer;
        renderPassInfo.renderArea.extent = pass.extent;

        vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
        vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
        vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
        vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pass.pipeline);
        vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    renderer.m_bloomPipelineLayout, 0, 1, &pass.descriptorSet, 0,
                                    nullptr);
        vk::vkCmdPushConstants(commandBuffer, renderer.m_bloomPipelineLayout,
                               VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                               static_cast<uint32_t>(sizeof(BloomPushConstants)), &pass.push);
        vk::vkCmdDraw(commandBuffer, 3, 1, 0, 0);
        vk::vkCmdEndRenderPass(commandBuffer);

        // 下一级 Bloom 通道会采样（或以 LOAD 方式读取）该目标；显式同步颜色写入到
        // 着色器 / 附件读取，否则可能读到未完成或旧内容，表现为 Bloom 逐帧闪烁。
        gpu::ImageBarrier(commandBuffer, pass.image, VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                          VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    }
}

void PostChain::RecordTonemap(Renderer& renderer, const FrameContext& context) {
    using TonemapPushConstants = Renderer::TonemapPushConstants;

    const VkCommandBuffer commandBuffer = context.commandBuffer;
    const uint32_t frameIndex = context.frameIndex;
    const Camera& camera = *context.camera;

    // 色调映射：输出到离屏视口纹理
    const VkExtent2D extent = renderer.m_viewportExtent;
    VkClearValue clear{};
    clear.color.float32[0] = 0.0f;
    clear.color.float32[1] = 0.0f;
    clear.color.float32[2] = 0.0f;
    clear.color.float32[3] = 1.0f;

    VkViewport viewport{};
    viewport.width = static_cast<float>(extent.width);
    viewport.height = static_cast<float>(extent.height);
    viewport.maxDepth = 1.0f;
    VkRect2D scissor{};
    scissor.extent = extent;

    VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    renderPassInfo.renderPass = renderer.m_tonemapRenderPass;
    renderPassInfo.framebuffer = res.tonemapFramebuffers[frameIndex];
    renderPassInfo.renderArea.extent = extent;
    renderPassInfo.clearValueCount = 1;
    renderPassInfo.pClearValues = &clear;

    vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
    vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
    vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, renderer.m_tonemapPipeline);
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                renderer.m_tonemapPipelineLayout, 0, 1,
                                &renderer.m_tonemapSets[frameIndex], 0, nullptr);
    TonemapPushConstants tonemapPush{};
    tonemapPush.exposure =
        renderer.m_settings.autoExposure ? res.autoExposureValue : renderer.m_settings.exposure;
    tonemapPush.bloomIntensity =
        renderer.m_settings.bloom ? renderer.m_settings.bloomIntensity : 0.0f;
    tonemapPush.aoStrength = renderer.m_settings.ssao ? renderer.m_settings.ssaoStrength : 0.0f;
    tonemapPush.tonemapMode = static_cast<float>(renderer.m_settings.tonemapMode);
    // 多采样深度无法采样：MSAA 开启时关闭依赖深度的效果。
    const bool depthValid = renderer.m_sampleCount == VK_SAMPLE_COUNT_1_BIT;
    tonemapPush.focusDistance = renderer.m_settings.dofFocusDistance;
    tonemapPush.dofRange = std::max(0.1f, renderer.m_settings.dofRange);
    tonemapPush.dofAperture = renderer.m_settings.dofAperture;
    tonemapPush.dofEnabled = (renderer.m_settings.dof && depthValid) ? 1.0f : 0.0f;
    tonemapPush.shutter = renderer.m_settings.motionShutter;
    tonemapPush.motionBlurEnabled =
        (renderer.m_settings.motionBlur && depthValid) ? 1.0f : 0.0f;
    tonemapPush.reflectionStrength = renderer.m_settings.ssrIntensity;
    tonemapPush.ssrEnabled = (renderer.m_settings.ssr && depthValid) ? 1.0f : 0.0f;
    tonemapPush.ssgiStrength =
        (renderer.m_settings.ssgi && depthValid) ? renderer.m_settings.ssgiIntensity : 0.0f;
    // 屏幕空间皮肤散射依赖 G-Buffer 材质掩码，仅延迟模式开启。
    tonemapPush.sssEnabled = renderer.m_deferredActive ? 1.0f : 0.0f;
    // NPR 描边依赖可采样深度与 G-Buffer 材质掩码，仅延迟模式可用。
    tonemapPush.outlineEnabled =
        (renderer.m_settings.outline && depthValid && renderer.m_deferredActive) ? 1.0f : 0.0f;
    tonemapPush.outlineStrength = renderer.m_settings.outlineStrength;
    tonemapPush.nearZ = camera.NearZ();
    tonemapPush.farZ = camera.FarZ();
    tonemapPush.colorContrast = renderer.m_settings.colorContrast;
    tonemapPush.colorSaturation = renderer.m_settings.colorSaturation;
    tonemapPush.colorTemperature = renderer.m_settings.colorTemperature;
    tonemapPush.vignette = renderer.m_settings.vignette;
    tonemapPush.debugView = static_cast<float>(renderer.m_settings.debugView);
    vk::vkCmdPushConstants(commandBuffer, renderer.m_tonemapPipelineLayout,
                           VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           static_cast<uint32_t>(sizeof(TonemapPushConstants)), &tonemapPush);
    vk::vkCmdDraw(commandBuffer, 3, 1, 0, 0);
    vk::vkCmdEndRenderPass(commandBuffer);
}

void PostChain::RecordAa(Renderer& renderer, const FrameContext& context) {
    using AaPushConstants = Renderer::AaPushConstants;

    const VkCommandBuffer commandBuffer = context.commandBuffer;
    const uint32_t frameIndex = context.frameIndex;

    // 视口纹理写入 → 抗锯齿 / ImGui 采样依赖
    {
        gpu::ImageBarrier(commandBuffer, res.viewportImages[frameIndex],
                          VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    }

    // 抗锯齿：FXAA / TAA 读取色调映射结果，写入后处理图像
    if (renderer.m_settings.aaMode != 0 && frameIndex < res.postFramebuffers.size() &&
        res.postFramebuffers[frameIndex] != VK_NULL_HANDLE &&
        renderer.m_aaSets.size() == Renderer::kMaxFramesInFlight) {
        const VkExtent2D extent = renderer.m_viewportExtent;
        VkClearValue clear{};
        clear.color.float32[3] = 1.0f;

        VkViewport viewport{};
        viewport.width = static_cast<float>(extent.width);
        viewport.height = static_cast<float>(extent.height);
        viewport.maxDepth = 1.0f;
        VkRect2D scissor{};
        scissor.extent = extent;

        const bool useTaa = renderer.m_settings.aaMode == 2;
        const uint32_t slot = frameIndex;
        const bool writeHistory = useTaa && res.taaWriteToHistory[slot];
        const VkFramebuffer aaFramebuffer =
            writeHistory ? res.aaHistoryFramebuffers[slot] : res.postFramebuffers[slot];

        // TAA 乒乓：读取“本帧不写入”的那一张作为历史，避免整帧拷贝。
        if (useTaa && renderer.m_aaSets[slot] != VK_NULL_HANDLE) {
            VkDescriptorImageInfo historyInfo{};
            historyInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            historyInfo.imageView =
                writeHistory ? res.postViews[slot] : res.aaHistoryViews[slot];
            historyInfo.sampler = renderer.m_postSampler;
            VkWriteDescriptorSet historyWrite{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            historyWrite.dstSet = renderer.m_aaSets[slot];
            historyWrite.dstBinding = 1;
            historyWrite.descriptorCount = 1;
            historyWrite.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            historyWrite.pImageInfo = &historyInfo;
            vk::vkUpdateDescriptorSets(renderer.m_context.Device(), 1, &historyWrite, 0, nullptr);
        }

        VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        renderPassInfo.renderPass = renderer.m_tonemapRenderPass;
        renderPassInfo.framebuffer = aaFramebuffer;
        renderPassInfo.renderArea.extent = extent;
        renderPassInfo.clearValueCount = 1;
        renderPassInfo.pClearValues = &clear;

        vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
        vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
        vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
        vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              useTaa ? renderer.m_taaPipeline : renderer.m_fxaaPipeline);
        vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    renderer.m_aaPipelineLayout, 0, 1,
                                    &renderer.m_aaSets[frameIndex], 0, nullptr);

        AaPushConstants aaPush{};
        aaPush.invWidth = 1.0f / static_cast<float>(extent.width);
        aaPush.invHeight = 1.0f / static_cast<float>(extent.height);
        aaPush.reset = (useTaa && !res.aaHistoryValid[frameIndex]) ? 1.0f : 0.0f;
        // 多采样深度无法采样，TAA 无法做重投影；此时直接输出当前帧，
        // 否则“高历史权重 + 无运动补偿”会让移动物体留下明显拖影。
        aaPush.blend = (renderer.m_sampleCount == VK_SAMPLE_COUNT_1_BIT) ? 0.85f : 0.0f;
        // 多采样深度无法直接采样，MSAA 开启时退化为不使用重投影。
        aaPush.reproject =
            (useTaa && renderer.m_sampleCount == VK_SAMPLE_COUNT_1_BIT) ? 1.0f : 0.0f;
        vk::vkCmdPushConstants(commandBuffer, renderer.m_aaPipelineLayout,
                               VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                               static_cast<uint32_t>(sizeof(AaPushConstants)), &aaPush);
        vk::vkCmdDraw(commandBuffer, 3, 1, 0, 0);
        vk::vkCmdEndRenderPass(commandBuffer);

        // 写入目标随 TAA 乒乓切换；渲染通道结束时已转为 SHADER_READ，这里补可见性屏障。
        const VkImage aaTargetImage =
            writeHistory ? res.aaHistoryImages[slot] : res.postImages[slot];
        gpu::ImageBarrier(commandBuffer, aaTargetImage, VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

        if (useTaa) {
            res.aaHistoryValid[slot] = true;
            res.taaWriteToHistory[slot] = !res.taaWriteToHistory[slot];
        }
    }
}

} // namespace vke
