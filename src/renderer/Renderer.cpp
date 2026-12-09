#define GLM_ENABLE_EXPERIMENTAL

#include "renderer/Renderer.h"

#include "core/Camera.h"
#include "core/Log.h"
#include "core/Window.h"
#include "renderer/frame/FrameContext.h"
#include "renderer/gpu/GpuImageUtils.h"

#include <imgui.h>
#include <imgui_impl_vulkan.h>
#include <imgui_impl_win32.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <utility>
#include <vector>

namespace vke {
namespace {



// 从视图投影矩阵提取 6 个归一化视锥平面（Vulkan 深度范围 [0,1]）。
void ExtractFrustumPlanes(const glm::mat4& viewProjection, glm::vec4 (&planes)[6]) {
    const glm::vec4 row0(viewProjection[0][0], viewProjection[1][0], viewProjection[2][0],
                         viewProjection[3][0]);
    const glm::vec4 row1(viewProjection[0][1], viewProjection[1][1], viewProjection[2][1],
                         viewProjection[3][1]);
    const glm::vec4 row2(viewProjection[0][2], viewProjection[1][2], viewProjection[2][2],
                         viewProjection[3][2]);
    const glm::vec4 row3(viewProjection[0][3], viewProjection[1][3], viewProjection[2][3],
                         viewProjection[3][3]);

    planes[0] = row3 + row0; // 左
    planes[1] = row3 - row0; // 右
    planes[2] = row3 + row1; // 下
    planes[3] = row3 - row1; // 上
    planes[4] = row2;        // 近
    planes[5] = row3 - row2; // 远

    for (glm::vec4& plane : planes) {
        const float length = glm::length(glm::vec3(plane));
        if (length > 0.0f) {
            plane /= length;
        }
    }
}

// 把 RGBA8 像素写成 P6 PPM（回归对比只需无损、易解析的格式）。
bool WritePpm(const std::filesystem::path& path, const uint8_t* pixels, uint32_t width,
              uint32_t height, bool bgra) {
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        return false;
    }
    out << "P6\n" << width << ' ' << height << "\n255\n";
    const size_t pixelCount = static_cast<size_t>(width) * height;
    std::vector<uint8_t> rgb(pixelCount * 3);
    for (size_t i = 0; i < pixelCount; ++i) {
        const uint8_t* src = pixels + i * 4;
        rgb[i * 3 + 0] = bgra ? src[2] : src[0];
        rgb[i * 3 + 1] = src[1];
        rgb[i * 3 + 2] = bgra ? src[0] : src[2];
    }
    out.write(reinterpret_cast<const char*>(rgb.data()),
              static_cast<std::streamsize>(rgb.size()));
    return out.good();
}


} // namespace

Renderer::~Renderer() {
    Shutdown();
}

bool Renderer::Init(Window& window, const std::filesystem::path& assetDir, bool enableValidation) {
    m_width = window.Width();
    m_height = window.Height();
    m_assetDir = assetDir;
    // 资产数据库必须在任何模型/贴图加载之前就绪，首次运行会按需生成。
    if (!m_assets.Initialize(assetDir)) {
        VKE_ERROR("资产数据库初始化失败，场景仍可运行但无法持久化 GUID");
    }
    if (!m_importCache.Initialize(assetDir / ".vke_cache")) {
        VKE_ERROR("导入缓存初始化失败，将退回到每次重新解析资产");
    }
    StartAssetWorker();
    m_hwnd = window.Hwnd();

    if (!m_context.Init(window.Hwnd(), window.Hinstance(), enableValidation)) {
        VKE_ERROR("Vulkan 上下文初始化失败");
        return false;
    }
    vk::vkGetPhysicalDeviceMemoryProperties(m_context.PhysicalDevice(), &m_memoryProperties);

    VkPhysicalDeviceFeatures deviceFeatures{};
    vk::vkGetPhysicalDeviceFeatures(m_context.PhysicalDevice(), &deviceFeatures);
    m_textureCompressionSupported = deviceFeatures.textureCompressionBC == VK_TRUE;
    VKE_LOG("纹理压缩 BC1/BC3: %s", m_textureCompressionSupported ? "支持" : "不支持（回退 RGBA8）");

    const VkPhysicalDeviceLimits& limits = m_context.PhysicalDeviceProperties().limits;
    m_maxAnisotropy = limits.maxSamplerAnisotropy;
    m_samplerAnisotropy = m_maxAnisotropy > 1.0f;
    m_msaaRequested = m_settings.msaa;
    m_sampleCount = ChooseSampleCount(m_msaaRequested);
    VKE_LOG("渲染配置: %ux MSAA, HDR(RGBA16F), 各向异性 %s", static_cast<uint32_t>(m_sampleCount),
            m_samplerAnisotropy ? "开启" : "关闭");

    if (!m_swapchain.Init(m_context, m_width, m_height)) {
        VKE_ERROR("交换链初始化失败");
        return false;
    }
    m_swapchainFormat = m_swapchain.Format();
    m_viewportExtent = {std::max(16u, m_width), std::max(16u, m_height)};
    m_pendingViewportExtent = m_viewportExtent;

    // 管线缓存要在任何管线创建之前就绪。
    CreatePipelineCache();

    if (!CreateCommandPool()) {
        return false;
    }
    if (!CreateRenderPasses() || !CreateOcclusionRenderPass() || !CreateShadowResources() ||
        !CreateLuminanceResources() ||
        !CreateSceneResources() || !CreateOcclusionResources() || !CreateTonemapFramebuffers() ||
        !CreateAaResources() ||
        !CreateUiFramebuffers() || !CreateBloomResources() || !CreateSsaoResources() ||
        !CreateSsrResources() || !CreateSsgiResources() || !CreatePlanarReflectionResources()) {
        return false;
    }
    if (!CreateDescriptorSetLayouts() || !CreatePipelineLayouts() || !CreatePipelines() ||
        !CreateSamplers()) {
        return false;
    }
    m_pipelinesReady = true;
    // Bindless 材质描述符必须在第一个材质创建之前就绪。
    if (!CreateBindlessMaterialResources()) {
        return false;
    }
    if (!CreateIblResources()) {
        return false;
    }
    if (!LoadModel() || !CreateMaterialResources() || !CreateSceneUniformBuffers()) {
        return false;
    }
    // GPU-driven 剔除属于可选加速：着色器缺失时回退到 CPU 剔除。
    if (!CreateGpuDrivenResources()) {
        VKE_LOG("GPU-driven 剔除初始化失败，回退到 CPU 剔除");
        DestroyGpuDrivenResources();
    }
    // 虚拟纹理资源必须先于场景描述符创建（绑定 12/13/14）。
    if (!CreateVirtualTextureResources()) {
        VKE_LOG("虚拟纹理初始化失败，回退普通贴图采样");
        DestroyVirtualTextureResources();
        // 至少创建 1x1 占位资源，保证描述符绑定有效。
        m_vt.valid = false;
        if (!CreateVirtualTextureResources()) {
            VKE_LOG("虚拟纹理占位资源创建失败");
        }
    }

    // 实验性加速结构：仅在设备启用光追扩展时建立，失败不影响光栅渲染。
    if (m_accelerationStructure.Init(m_context.Device(), m_context.PhysicalDevice(),
                                     m_memoryProperties, m_commandPool,
                                     m_context.GraphicsQueue())) {
        m_asDirty = true;
        RebuildAccelerationStructures();
    }

    // 光追预览管线：着色器、SBT 与描述符，失败时保持光栅渲染。
    if (m_context.Capabilities().rayTracingPipelineEnabled &&
        m_rayTracingPass.Init(m_context.Device(), m_context.PhysicalDevice(), m_memoryProperties,
                              m_assetDir / "shaders", m_pipelineCache)) {
        if (m_rayTracingPass.CreateOutputs(m_viewportExtent)) {
            m_asDirty = true; // 首帧重建时同步网格地址表
        }
    }

    // 默认演示光源：一个暖色点光 + 一个冷色聚光。
    if (m_lights.empty()) {
        LightDesc pointLight;
        pointLight.type = 1;
        pointLight.position = glm::vec3(3.0f, 3.0f, 2.0f);
        pointLight.color = glm::vec3(1.0f, 0.55f, 0.25f);
        pointLight.intensity = 20.0f;
        pointLight.range = 12.0f;
        m_lights.push_back(pointLight);

        LightDesc spotLight;
        spotLight.type = 2;
        spotLight.position = glm::vec3(-3.0f, 4.5f, -2.0f);
        spotLight.direction = glm::vec3(0.4f, -1.0f, 0.3f);
        spotLight.color = glm::vec3(0.3f, 0.6f, 1.0f);
        spotLight.intensity = 30.0f;
        spotLight.range = 16.0f;
        spotLight.innerConeDeg = 15.0f;
        spotLight.outerConeDeg = 28.0f;
        m_lights.push_back(spotLight);
    }
    if (!CreateSceneDescriptors() || !CreateOitDescriptors() || !CreateBloomDescriptors() ||
        !CreateSsaoDescriptors() || !CreateSsrDescriptors() || !CreateSsgiDescriptors() ||
        !CreateTonemapDescriptors() || !CreateAaDescriptors() ||
        !CreateShadowInstanceDescriptors() || !CreatePlanarReflectionDescriptors()) {
        return false;
    }
    if (!CreateCommandBuffers() || !CreateSyncObjects() || !CreateQueryPool()) {
        return false;
    }
    // 聚簇 compute 属于可选加速：创建失败时保留 CPU 分配路径。
    if (!CreateClusterComputeResources()) {
        VKE_LOG("聚簇 compute 初始化失败，回退到 CPU 光源分配");
    }
    if (!InitImGui()) {
        VKE_LOG("ImGui 初始化失败，继续无调试面板运行");
    } else {
        CreateViewportTextureIds();
        CreateRtTextureIds();
    }

    return true;
}

VkSampleCountFlagBits Renderer::ChooseSampleCount(bool enableMsaa) const {
    if (!enableMsaa) {
        return VK_SAMPLE_COUNT_1_BIT;
    }
    VkImageFormatProperties properties{};
    const VkResult result = vk::vkGetPhysicalDeviceImageFormatProperties(
        m_context.PhysicalDevice(), kHdrFormat, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0, &properties);
    if (result == VK_SUCCESS && (properties.sampleCounts & VK_SAMPLE_COUNT_4_BIT) != 0) {
        return VK_SAMPLE_COUNT_4_BIT;
    }
    return VK_SAMPLE_COUNT_1_BIT;
}














































bool Renderer::CreatePipelineCache() {
    m_pipelineCachePath = m_assetDir / ".vke_cache" / "pipeline.cache";
    std::vector<char> initialData;
    std::ifstream file(m_pipelineCachePath, std::ios::binary | std::ios::ate);
    if (file) {
        const std::streamsize size = file.tellg();
        if (size > 0) {
            initialData.resize(static_cast<size_t>(size));
            file.seekg(0, std::ios::beg);
            if (!file.read(initialData.data(), size)) {
                initialData.clear();
            }
        }
    }

    VkPipelineCacheCreateInfo createInfo{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    createInfo.initialDataSize = initialData.size();
    createInfo.pInitialData = initialData.empty() ? nullptr : initialData.data();
    if (vk::vkCreatePipelineCache(m_context.Device(), &createInfo, nullptr, &m_pipelineCache) !=
        VK_SUCCESS) {
        m_pipelineCache = VK_NULL_HANDLE;
        VKE_LOG("管线缓存创建失败，本次运行不使用缓存");
        return false;
    }
    if (!initialData.empty()) {
        VKE_LOG("管线缓存已加载: %zu KB", initialData.size() / 1024);
    }
    return true;
}

void Renderer::SavePipelineCache() {
    if (m_pipelineCache == VK_NULL_HANDLE || m_pipelineCachePath.empty()) {
        return;
    }
    size_t size = 0;
    if (vk::vkGetPipelineCacheData(m_context.Device(), m_pipelineCache, &size, nullptr) !=
            VK_SUCCESS ||
        size == 0) {
        return;
    }
    std::vector<char> data(size);
    if (vk::vkGetPipelineCacheData(m_context.Device(), m_pipelineCache, &size, data.data()) !=
        VK_SUCCESS) {
        return;
    }
    std::error_code error;
    std::filesystem::create_directories(m_pipelineCachePath.parent_path(), error);
    std::ofstream out(m_pipelineCachePath, std::ios::binary | std::ios::trunc);
    if (!out) {
        VKE_LOG("管线缓存写入失败: %s", m_pipelineCachePath.string().c_str());
        return;
    }
    out.write(data.data(), static_cast<std::streamsize>(size));
    VKE_LOG("管线缓存已保存: %zu KB", size / 1024);
}

bool Renderer::CreateSceneDescriptors() {
    {
        VkDescriptorPoolSize poolSizes[3]{};
        poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        poolSizes[0].descriptorCount = kMaxFramesInFlight;
        poolSizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        // 绑定 1~4、10、11 为贴图，12/13 为虚拟纹理图集与页表。
        poolSizes[1].descriptorCount = kMaxFramesInFlight * 8;
        poolSizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        // 绑定 5~9 为场景存储缓冲，14 为虚拟纹理反馈。
        poolSizes[2].descriptorCount = kMaxFramesInFlight * 6;

        VkDescriptorPoolCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        createInfo.maxSets = kMaxFramesInFlight;
        createInfo.poolSizeCount = 3;
        createInfo.pPoolSizes = poolSizes;
        VKE_VK_CHECK(vk::vkCreateDescriptorPool(m_context.Device(), &createInfo, nullptr, &m_scenePool));
    }

    std::vector<VkDescriptorSetLayout> layouts(kMaxFramesInFlight, m_sceneSetLayout);
    m_sceneSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);

    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_scenePool;
    allocateInfo.descriptorSetCount = kMaxFramesInFlight;
    allocateInfo.pSetLayouts = layouts.data();
    VKE_VK_CHECK(vk::vkAllocateDescriptorSets(m_context.Device(), &allocateInfo, m_sceneSets.data()));

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkDescriptorBufferInfo bufferInfo{};
        bufferInfo.buffer = m_sceneUniformBuffers[i].buffer;
        bufferInfo.range = sizeof(SceneUniform);

        VkDescriptorImageInfo shadowInfo{};
        shadowInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        shadowInfo.imageView = m_shadowPass.res.shadowArrayViews[i];
        shadowInfo.sampler = m_shadowPass.res.shadowSampler;

        VkDescriptorImageInfo irradianceInfo{};
        irradianceInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        irradianceInfo.imageView = m_irradianceTexture.view;
        irradianceInfo.sampler = m_cubeSampler;

        VkDescriptorImageInfo prefilteredInfo{};
        prefilteredInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        prefilteredInfo.imageView = m_prefilteredTexture.view;
        prefilteredInfo.sampler = m_cubeSampler;

        VkDescriptorImageInfo brdfInfo{};
        brdfInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        brdfInfo.imageView = m_brdfTexture.view;
        brdfInfo.sampler = m_lutSampler;

        VkDescriptorBufferInfo instanceInfo{};
        instanceInfo.buffer = m_instanceBuffers[i].buffer;
        instanceInfo.range = VK_WHOLE_SIZE;

        VkDescriptorBufferInfo lightInfo{};
        lightInfo.buffer = m_lightBuffers[i].buffer;
        lightInfo.range = VK_WHOLE_SIZE;

        VkDescriptorBufferInfo clusterCountInfo{};
        clusterCountInfo.buffer = m_clusterCountBuffers[i].buffer;
        clusterCountInfo.range = VK_WHOLE_SIZE;

        VkDescriptorBufferInfo clusterIndexInfo{};
        clusterIndexInfo.buffer = m_clusterIndexBuffers[i].buffer;
        clusterIndexInfo.range = VK_WHOLE_SIZE;

        VkDescriptorBufferInfo lightMatrixInfo{};
        lightMatrixInfo.buffer = m_shadowPass.res.lightShadowMatrixBuffers[i].buffer;
        lightMatrixInfo.range = VK_WHOLE_SIZE;

        VkDescriptorImageInfo lightShadowInfo{};
        lightShadowInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        lightShadowInfo.imageView = m_shadowPass.res.lightShadowArrayViews[i];
        lightShadowInfo.sampler = m_shadowPass.res.lightShadowSampler;

        // 平面反射结果：未创建时绑定占位深度，着色器按强度 0 跳过采样。
        VkDescriptorImageInfo reflectionInfo{};
        reflectionInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        reflectionInfo.imageView = (i < m_planarReflectionTextures.size() &&
                                    m_planarReflectionTextures[i].view != VK_NULL_HANDLE)
                                       ? m_planarReflectionTextures[i].view
                                       : m_scenePass.res.dummyDepthTexture.view;
        reflectionInfo.sampler = m_postSampler;

        VkWriteDescriptorSet writes[12]{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet = m_sceneSets[i];
        writes[0].dstBinding = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[0].pBufferInfo = &bufferInfo;

        const VkDescriptorImageInfo* imageInfos[4] = {&shadowInfo, &irradianceInfo, &prefilteredInfo,
                                                     &brdfInfo};
        for (uint32_t binding = 1; binding < 5; ++binding) {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = m_sceneSets[i];
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[binding].pImageInfo = imageInfos[binding - 1];
        }

        writes[5].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[5].dstSet = m_sceneSets[i];
        writes[5].dstBinding = 5;
        writes[5].descriptorCount = 1;
        writes[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[5].pBufferInfo = &instanceInfo;

        VkDescriptorBufferInfo* lightInfos[4] = {&lightInfo, &clusterCountInfo, &clusterIndexInfo,
                                                 &lightMatrixInfo};
        for (uint32_t b = 6; b < 10; ++b) {
            writes[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[b].dstSet = m_sceneSets[i];
            writes[b].dstBinding = b;
            writes[b].descriptorCount = 1;
            writes[b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[b].pBufferInfo = lightInfos[b - 6];
        }

        writes[10].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[10].dstSet = m_sceneSets[i];
        writes[10].dstBinding = 10;
        writes[10].descriptorCount = 1;
        writes[10].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[10].pImageInfo = &lightShadowInfo;

        writes[11].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[11].dstSet = m_sceneSets[i];
        writes[11].dstBinding = 11;
        writes[11].descriptorCount = 1;
        writes[11].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[11].pImageInfo = &reflectionInfo;

        vk::vkUpdateDescriptorSets(m_context.Device(), 12, writes, 0, nullptr);
    }
    // 虚拟纹理绑定 12/13/14（主场景描述符）。
    UpdateVirtualTextureDescriptors();
    return true;
}










void Renderer::UpdateAutoExposure(float timeSeconds) {
    float dt = 1.0f / 60.0f;
    if (m_postChain.res.hasFrameTime) {
        dt = std::clamp(timeSeconds - m_postChain.res.lastFrameSeconds, 0.0f, 0.1f);
    }
    m_postChain.res.lastFrameSeconds = timeSeconds;
    m_postChain.res.hasFrameTime = true;

    if (!m_settings.autoExposure) {
        m_postChain.res.autoExposureValue = m_settings.exposure;
        return;
    }

    // 回读的是上一轮 1x1 平均 log2 亮度。
    float avgLogLuminance = std::log2(0.18f);
    if (m_frameIndex < m_postChain.res.exposureReadbackMapped.size() &&
        m_postChain.res.exposureReadbackMapped[m_frameIndex] != nullptr) {
        const float value = *static_cast<const float*>(m_postChain.res.exposureReadbackMapped[m_frameIndex]);
        if (std::isfinite(value)) {
            avgLogLuminance = value;
        }
    }

    const float avgLuminance = std::exp2(avgLogLuminance);
    float target = 0.18f / std::max(avgLuminance, 1e-4f);
    target *= std::exp2(m_settings.exposureCompensation);
    // 下限提高，防止极端亮场景把曝光压到近乎全黑。
    target = std::clamp(target, 0.05f, 64.0f);

    const float blend = 1.0f - std::exp(-std::max(m_settings.adaptationSpeed, 0.05f) * dt);
    m_postChain.res.autoExposureValue += (target - m_postChain.res.autoExposureValue) * blend;
    m_postChain.res.autoExposureValue = std::clamp(m_postChain.res.autoExposureValue, 0.01f, 64.0f);
}

void Renderer::CullInstances(const Camera& camera) {
    const glm::mat4 viewProjection = camera.ViewProjection();
    m_visibleInstances.clear();
    m_visibleInstances.reserve(m_drawInstances.size());

    glm::vec4 planes[6]{};
    ExtractFrustumPlanes(viewProjection, planes);

    const bool frustumCulling = m_settings.frustumCulling;
    const bool enableLod = m_settings.lod;
    // 屏幕像素半径 = worldRadius * |projYY| * viewportHeight * 0.5 / 相机距离。
    // 注意 Camera::Projection() 为 Vulkan 翻转了 Y，projYY 为负，这里取绝对值。
    const float projectionScale =
        std::abs(camera.Projection()[1][1]) * static_cast<float>(m_viewportExtent.height) * 0.5f;
    const float lodBias = std::max(m_settings.lodBias, 0.05f);
    const glm::vec3 cameraPosition = camera.Position();

    for (uint32_t i = 0; i < static_cast<uint32_t>(m_drawInstances.size()); ++i) {
        const SceneObjectDesc& instance = m_drawInstances[i];
        if (!instance.visible || instance.decal || instance.meshIndex >= m_meshes.size()) {
            continue;
        }
        const GpuMesh& mesh = m_meshes[instance.meshIndex];
        const glm::mat4 model = WorldTransform(i);
        const glm::vec3 center = glm::vec3(model * glm::vec4(mesh.boundsCenter, 1.0f));
        const float scale = std::max({glm::length(glm::vec3(model[0])), glm::length(glm::vec3(model[1])),
                                      glm::length(glm::vec3(model[2]))});
        const float radius = mesh.boundsRadius * scale;

        if (frustumCulling) {
            bool visible = true;
            for (const glm::vec4& plane : planes) {
                if (glm::dot(plane, glm::vec4(center, 1.0f)) < -radius) {
                    visible = false;
                    break;
                }
            }
            if (!visible) {
                continue;
            }
        }

        // 按投影屏幕半径选择 LOD 级别（0 原始 / 1 / 2 简化）。
        uint32_t meshIndex = instance.meshIndex;
        if (enableLod && instance.meshIndex < m_meshLods.size()) {
            const float distance = std::max(glm::length(center - cameraPosition), 1.0e-3f);
            const float pixelRadius = radius * projectionScale / distance * lodBias;
            const uint32_t lod = pixelRadius > 180.0f ? 0u : (pixelRadius > 60.0f ? 1u : 2u);
            const std::array<uint32_t, 3>& lods = m_meshLods[instance.meshIndex];
            if (lods[lod] < m_meshes.size()) {
                meshIndex = lods[lod];
            }
        }
        m_visibleInstances.push_back({i, meshIndex});
    }
}

void Renderer::ApplyOcclusionCulling(const Camera& camera, uint32_t frameIndex) {
    m_occlusionCulledCount = 0;
    if (!m_settings.occlusionCulling || m_occlusionPipeline == VK_NULL_HANDLE ||
        frameIndex >= m_occlusionReadbackMapped.size() || !m_occlusionDataValid[frameIndex] ||
        frameIndex >= m_occlusionSlotViewProjection.size()) {
        return;
    }
    const float* depthBuffer = static_cast<const float*>(m_occlusionReadbackMapped[frameIndex]);
    if (depthBuffer == nullptr || m_occlusionWidth == 0 || m_occlusionHeight == 0) {
        return;
    }

    // 深度图来自记录它的那一帧；相机移动后屏幕映射会错位，此时保守地跳过遮挡剔除。
    const glm::mat4 viewProjection = camera.ViewProjection();
    const glm::mat4& captured = m_occlusionSlotViewProjection[frameIndex];
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            if (std::abs(viewProjection[column][row] - captured[column][row]) > 1.0e-4f) {
                return;
            }
        }
    }

    const float nearZ = camera.NearZ();
    const float farZ = camera.FarZ();
    const glm::mat4 projectionMatrix = camera.Projection();
    const float halfHeight = static_cast<float>(m_occlusionHeight) * 0.5f;
    const int width = static_cast<int>(m_occlusionWidth);
    const int height = static_cast<int>(m_occlusionHeight);

    // 把 [0,1] 非线性深度还原成视空间线性距离，便于和包围球比较。
    auto linearize = [nearZ, farZ](float depth) {
        const float denominator = farZ - std::clamp(depth, 0.0f, 1.0f) * (farZ - nearZ);
        return nearZ * farZ / std::max(denominator, 1.0e-6f);
    };

    size_t write = 0;
    for (const VisibleInstance& visible : m_visibleInstances) {
        bool culled = false;
        if (visible.objectIndex < m_drawInstances.size()) {
            const SceneObjectDesc& instance = m_drawInstances[visible.objectIndex];
            if (instance.meshIndex >= m_meshes.size()) {
                m_visibleInstances[write++] = visible;
                continue;
            }
            const GpuMesh& mesh = m_meshes[instance.meshIndex];
            const glm::mat4 model = WorldTransform(visible.objectIndex);
            const glm::vec3 center = glm::vec3(model * glm::vec4(mesh.boundsCenter, 1.0f));
            const float scale =
                std::max({glm::length(glm::vec3(model[0])), glm::length(glm::vec3(model[1])),
                          glm::length(glm::vec3(model[2]))});
            const float radius = mesh.boundsRadius * scale;

            const glm::vec4 clip = viewProjection * glm::vec4(center, 1.0f);
            if (clip.w > nearZ) {
                const float pixelRadius =
                    radius * std::abs(projectionMatrix[1][1]) * halfHeight / clip.w;
                // 过大的物体自身可能就是遮挡物，避免误剔除。
                if (pixelRadius < static_cast<float>(m_occlusionHeight) * 0.35f) {
                    const float cx = (clip.x / clip.w * 0.5f + 0.5f) * static_cast<float>(width);
                    const float cy = (clip.y / clip.w * 0.5f + 0.5f) * static_cast<float>(height);
                    const int xMin = static_cast<int>(std::floor(cx - pixelRadius));
                    const int xMax = static_cast<int>(std::ceil(cx + pixelRadius));
                    const int yMin = static_cast<int>(std::floor(cy - pixelRadius));
                    const int yMax = static_cast<int>(std::ceil(cy + pixelRadius));
                    // 屏幕包围盒必须完整落在深度图内，否则保守保留。
                    if (xMin >= 0 && yMin >= 0 && xMax < width && yMax < height) {
                        // 先在包围盒内均匀采样，再逐像素补采四条边界，
                        // 避免漏掉轮廓外的远处像素而把部分可见的物体误剔除。
                        float maxDepth = 0.0f;
                        const int countX = std::clamp(xMax - xMin + 1, 2, 24);
                        const int countY = std::clamp(yMax - yMin + 1, 2, 24);
                        for (int iy = 0; iy < countY; ++iy) {
                            const int y = yMin + (yMax - yMin) * iy / (countY - 1);
                            for (int ix = 0; ix < countX; ++ix) {
                                const int x = xMin + (xMax - xMin) * ix / (countX - 1);
                                maxDepth = std::max(maxDepth, depthBuffer[y * width + x]);
                            }
                        }
                        for (int x = xMin; x <= xMax; ++x) {
                            maxDepth = std::max(maxDepth, depthBuffer[yMin * width + x]);
                            maxDepth = std::max(maxDepth, depthBuffer[yMax * width + x]);
                        }
                        for (int y = yMin; y <= yMax; ++y) {
                            maxDepth = std::max(maxDepth, depthBuffer[y * width + xMin]);
                            maxDepth = std::max(maxDepth, depthBuffer[y * width + xMax]);
                        }
                        const float nearest = clip.w - radius;
                        if (nearest > nearZ) {
                            const float occluder = linearize(maxDepth);
                            const float bias = 1.0f + nearest * 0.02f;
                            culled = nearest > occluder + bias;
                        }
                    }
                }
            }
        }
        if (culled) {
            ++m_occlusionCulledCount;
        } else {
            m_visibleInstances[write++] = visible;
        }
    }
    m_visibleInstances.resize(write);
}

void Renderer::CullShadowCasters(const glm::mat4& lightViewProjection,
                                 std::vector<uint32_t>& out) const {
    out.clear();
    out.reserve(m_drawInstances.size());

    glm::vec4 planes[6]{};
    ExtractFrustumPlanes(lightViewProjection, planes);

    for (uint32_t i = 0; i < static_cast<uint32_t>(m_drawInstances.size()); ++i) {
        const SceneObjectDesc& instance = m_drawInstances[i];
        if (!instance.visible || instance.decal || instance.meshIndex >= m_meshes.size()) {
            continue;
        }
        const GpuMesh& mesh = m_meshes[instance.meshIndex];
        const glm::mat4 model = WorldTransform(i);
        const glm::vec3 center = glm::vec3(model * glm::vec4(mesh.boundsCenter, 1.0f));
        const float scale = std::max({glm::length(glm::vec3(model[0])), glm::length(glm::vec3(model[1])),
                                      glm::length(glm::vec3(model[2]))});
        const float radius = mesh.boundsRadius * scale;

        bool visible = true;
        for (const glm::vec4& plane : planes) {
            if (glm::dot(plane, glm::vec4(center, 1.0f)) < -radius) {
                visible = false;
                break;
            }
        }
        if (visible) {
            out.push_back(i);
        }
    }
}

// 聚簇 compute 的单次派发：每个线程处理一个簇。
void Renderer::RecordClusterDispatch(VkCommandBuffer commandBuffer, uint32_t frameIndex,
                                     const Camera& camera) {
    if (frameIndex >= m_clusterSets.size() || m_clusterPipeline == VK_NULL_HANDLE) {
        return;
    }
    vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_clusterPipeline);
    VkDescriptorSet set = m_clusterSets[frameIndex];
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                m_clusterPipelineLayout, 0, 1, &set, 0, nullptr);

    ClusterPushConstants pushConstants{};
    pushConstants.view = camera.View();
    pushConstants.clusterParams =
        glm::vec4(camera.NearZ(), camera.FarZ(), std::tan(camera.FovYRadians() * 0.5f),
                  camera.Aspect());
    pushConstants.lightInfo.x =
        static_cast<int>(std::min(static_cast<uint32_t>(m_lights.size()), kMaxLights));
    vk::vkCmdPushConstants(commandBuffer, m_clusterPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                           sizeof(pushConstants), &pushConstants);

    constexpr uint32_t kGroupSize = 64;
    const uint32_t groupCount = (kClusterCount + kGroupSize - 1) / kGroupSize;
    vk::vkCmdDispatch(commandBuffer, groupCount, 1, 1);
}

// 在独立 compute 队列提交本帧聚簇任务，信号量交给图形队列等待。
bool Renderer::SubmitClusterCompute(uint32_t frameIndex, const Camera& camera) {
    if (frameIndex >= m_computeCommandBuffers.size() ||
        frameIndex >= m_computeFinished.size()) {
        return false;
    }
    VkCommandBuffer commandBuffer = m_computeCommandBuffers[frameIndex];
    vk::vkResetCommandBuffer(commandBuffer, 0);

    VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vk::vkBeginCommandBuffer(commandBuffer, &beginInfo) != VK_SUCCESS) {
        return false;
    }
    RecordClusterDispatch(commandBuffer, frameIndex, camera);

    // 让写入在本队列完成，后续信号量负责跨队列可见性。
    VkBufferMemoryBarrier barriers[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        barriers[i].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        barriers[i].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barriers[i].dstAccessMask = 0;
        barriers[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barriers[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barriers[i].offset = 0;
        barriers[i].size = VK_WHOLE_SIZE;
    }
    barriers[0].buffer = m_clusterCountBuffers[frameIndex].buffer;
    barriers[1].buffer = m_clusterIndexBuffers[frameIndex].buffer;
    vk::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 2, barriers, 0,
                             nullptr);

    if (vk::vkEndCommandBuffer(commandBuffer) != VK_SUCCESS) {
        return false;
    }

    VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &commandBuffer;
    submitInfo.signalSemaphoreCount = 1;
    submitInfo.pSignalSemaphores = &m_computeFinished[frameIndex];
    const VkResult result =
        vk::vkQueueSubmit(m_context.ComputeQueue(), 1, &submitInfo, VK_NULL_HANDLE);
    if (result != VK_SUCCESS) {
        VKE_ERROR("提交聚簇 compute 失败 (%d)，改为图形队列内派发", static_cast<int>(result));
        return false;
    }
    return true;
}

// 虚拟纹理分页：读取上一帧反馈，把缺失页从源像素上传到图集并更新页表。
void Renderer::UpdateVirtualTextureStreaming(uint32_t frameIndex) {
    if (!m_vt.valid || !m_vt.gpuReady || frameIndex >= m_vt.feedbackMapped.size()) {
        return;
    }
    auto* feedback = static_cast<uint32_t*>(m_vt.feedbackMapped[frameIndex]);
    if (feedback == nullptr) {
        return;
    }
    const uint32_t tilesX = m_vt.tilesX;
    const uint32_t tilesY = m_vt.tilesY;
    const uint32_t pageCount = tilesX * tilesY;
    if (pageCount == 0 || m_vt.sourceRgba.empty()) {
        return;
    }

    struct PendingTile {
        uint32_t page = 0;
        uint32_t srcX = 0;
        uint32_t srcY = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        VkDeviceSize offset = 0;
    };
    std::vector<PendingTile> pending;
    for (uint32_t i = 0; i < pageCount && pending.size() < kVirtualMaxUploadsPerFrame; ++i) {
        if (feedback[i] == 0 || m_vt.pageTable[i] != 0xFFFFFFFFu) {
            continue;
        }
        const uint32_t srcX = (i % tilesX) * kVirtualTileSize;
        const uint32_t srcY = (i / tilesX) * kVirtualTileSize;
        const uint32_t width = std::min(kVirtualTileSize, m_vt.sourceWidth - std::min(srcX, m_vt.sourceWidth));
        const uint32_t height = std::min(kVirtualTileSize, m_vt.sourceHeight - std::min(srcY, m_vt.sourceHeight));
        if (width == 0 || height == 0) {
            // 越界页直接视为空页，避免反复请求。
            m_vt.pageTable[i] = i;
            ++m_vt.residentPages;
            continue;
        }
        PendingTile tile;
        tile.page = i;
        tile.srcX = srcX;
        tile.srcY = srcY;
        tile.width = width;
        tile.height = height;
        pending.push_back(tile);
    }
    // 反馈每帧重新累积（本帧槽 GPU 工作已完成，可安全清零）。
    std::memset(feedback, 0, sizeof(uint32_t) * pageCount);
    if (pending.empty()) {
        return;
    }

    // 按页把源像素拷贝到暂存缓冲的连续区域。
    auto* staging = static_cast<uint8_t*>(m_vt.tileStagingMapped);
    VkDeviceSize offset = 0;
    for (PendingTile& tile : pending) {
        tile.offset = offset;
        for (uint32_t row = 0; row < tile.height; ++row) {
            const uint8_t* src = m_vt.sourceRgba.data() +
                                 (static_cast<size_t>(tile.srcY + row) * m_vt.sourceWidth + tile.srcX) * 4;
            std::memcpy(staging + offset + static_cast<VkDeviceSize>(row) * tile.width * 4, src,
                        static_cast<size_t>(tile.width) * 4);
        }
        offset += static_cast<VkDeviceSize>(tile.width) * tile.height * 4;
        m_vt.pageTable[tile.page] = tile.page;
        ++m_vt.residentPages;
    }
    std::memcpy(m_vt.pageTableStagingMapped, m_vt.pageTable.data(),
                sizeof(uint32_t) * pageCount);
    VKE_LOG("虚拟纹理分页上传: %zu 页（常驻 %u/%u）", pending.size(), m_vt.residentPages,
            pageCount);

    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    if (!BeginSingleTimeCommands(commandBuffer)) {
        return;
    }

    gpu::ImageBarrier(commandBuffer, m_vt.atlas.image, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT);

    gpu::ImageBarrier(commandBuffer, m_vt.pageTableImage, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT);

    VkBufferImageCopy regions[kVirtualMaxUploadsPerFrame]{};
    uint32_t regionCount = 0;
    for (const PendingTile& tile : pending) {
        VkBufferImageCopy& region = regions[regionCount++];
        region.bufferOffset = tile.offset;
        region.bufferRowLength = tile.width;
        region.bufferImageHeight = tile.height;
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.layerCount = 1;
        region.imageOffset = {static_cast<int32_t>(tile.srcX), static_cast<int32_t>(tile.srcY), 0};
        region.imageExtent = {tile.width, tile.height, 1};
    }
    vk::vkCmdCopyBufferToImage(commandBuffer, m_vt.tileStaging.buffer, m_vt.atlas.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, regionCount, regions);

    VkBufferImageCopy tableRegion{};
    tableRegion.bufferRowLength = tilesX;
    tableRegion.bufferImageHeight = tilesY;
    tableRegion.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    tableRegion.imageSubresource.layerCount = 1;
    tableRegion.imageExtent = {tilesX, tilesY, 1};
    vk::vkCmdCopyBufferToImage(commandBuffer, m_vt.pageTableStaging.buffer, m_vt.pageTableImage,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &tableRegion);

    gpu::ImageBarrier(commandBuffer, m_vt.atlas.image, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    gpu::ImageBarrier(commandBuffer, m_vt.pageTableImage, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

    EndSingleTimeCommands(commandBuffer);
}

// GPU-driven 剔除的单帧记录：清零计数 → 统计 → 前缀和 → 压缩写回 → 图形阶段同步。
void Renderer::RecordGpuCull(VkCommandBuffer commandBuffer, uint32_t frameIndex,
                             const Camera& camera, uint32_t groupCount, uint32_t instanceCount) {
    if (m_cullPipeline == VK_NULL_HANDLE || m_cullPipelineLayout == VK_NULL_HANDLE ||
        frameIndex >= m_cullSets.size() || frameIndex >= m_gpuGroupCountBuffers.size() ||
        frameIndex >= m_gpuIndirectBuffers.size() || frameIndex >= m_instanceBuffers.size()) {
        return;
    }
    groupCount = std::min(groupCount, kMaxGpuDrawGroups);
    instanceCount = std::min(instanceCount, kMaxInstances);
    if (groupCount == 0 || instanceCount == 0) {
        return;
    }

    const VkCommandBuffer cmd = commandBuffer;
    // 每组计数清零，填充范围按本帧实际组数。
    vk::vkCmdFillBuffer(cmd, m_gpuGroupCountBuffers[frameIndex].buffer, 0,
                        static_cast<VkDeviceSize>(sizeof(uint32_t)) * groupCount, 0);

    auto barrier = [cmd](VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage,
                         VkAccessFlags srcAccess, VkAccessFlags dstAccess) {
        VkMemoryBarrier memoryBarrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        memoryBarrier.srcAccessMask = srcAccess;
        memoryBarrier.dstAccessMask = dstAccess;
        vk::vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 1, &memoryBarrier, 0, nullptr, 0,
                                 nullptr);
    };
    barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);

    vk::vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_cullPipeline);
    const VkDescriptorSet set = m_cullSets[frameIndex];
    vk::vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_cullPipelineLayout, 0, 1,
                                &set, 0, nullptr);

    GpuCullPushConstants push{};
    ExtractFrustumPlanes(camera.ViewProjection(), push.planes);
    push.counts = glm::uvec4(instanceCount, groupCount,
                             m_settings.frustumCulling ? 1u : 0u, 0u);
    push.misc.x = kMaxInstances;

    const uint32_t groupCountX = (instanceCount + 63) / 64;
    auto dispatch = [&](uint32_t phase) {
        push.counts.w = phase;
        vk::vkCmdPushConstants(cmd, m_cullPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                               sizeof(push), &push);
        // 前缀和阶段只需要一个工作组，其余阶段按实例数派发。
        vk::vkCmdDispatch(cmd, phase == 1u ? 1u : groupCountX, 1, 1);
    };

    // 阶段 0：统计每组可见实例数。
    dispatch(0u);
    barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    // 阶段 1：前缀和并写间接命令。
    dispatch(1u);
    barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    // 阶段 2：把可见实例矩阵压缩写入输出区。
    dispatch(2u);

    // 结果供间接绘制与顶点着色器读取。
    barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
            VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
}

void Renderer::RecordCommandBuffer(const FrameContext& context, bool clearOnly) {
    VkCommandBuffer commandBuffer = context.commandBuffer;
    const uint32_t imageIndex = context.imageIndex;
    VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vk::vkBeginCommandBuffer(commandBuffer, &beginInfo);

    if (clearOnly) {
        const VkExtent2D extent = m_swapchain.Extent();
        VkClearValue clear{};
        clear.color.float32[3] = 1.0f;
        VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        info.renderPass = m_uiRenderPass;
        info.framebuffer = m_uiFramebuffers[imageIndex];
        info.renderArea.extent = extent;
        info.clearValueCount = 1;
        info.pClearValues = &clear;
        vk::vkCmdBeginRenderPass(commandBuffer, &info, VK_SUBPASS_CONTENTS_INLINE);
        vk::vkCmdEndRenderPass(commandBuffer);
        vk::vkEndCommandBuffer(commandBuffer);
        return;
    }

    // 聚簇 compute（未使用独立队列时内联到图形命令缓冲开头）。
    if (context.clusterDispatch && context.camera != nullptr &&
        context.frameIndex < m_clusterCountBuffers.size()) {
        RecordClusterDispatch(commandBuffer, context.frameIndex, *context.camera);
        // compute 写入 → 片段着色器读取的可见性屏障。
        VkBufferMemoryBarrier barriers[2]{};
        for (uint32_t i = 0; i < 2; ++i) {
            barriers[i].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            barriers[i].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            barriers[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            barriers[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barriers[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barriers[i].offset = 0;
            barriers[i].size = VK_WHOLE_SIZE;
        }
        barriers[0].buffer = m_clusterCountBuffers[context.frameIndex].buffer;
        barriers[1].buffer = m_clusterIndexBuffers[context.frameIndex].buffer;
        vk::vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 2,
                                 barriers, 0, nullptr);
    }

    // 分通道计时：起始时间戳 + 每个通道结束后各写一个时间戳。
    // 暂停时跳过场景与后处理，仅保留 UI 通道。
    const bool rtPreview = !m_renderPaused && m_settings.rayTracing &&
                           m_rayTracingPass.PipelineReady() &&
                           m_accelerationStructure.Tlas() != VK_NULL_HANDLE;
    if (rtPreview) {
        // 光追预览：跳过整条光栅 / 后处理链路，只追踪 TLAS。
        const int mode = std::clamp(m_settings.rayTracingMode, 0,
                                    static_cast<int>(RayTracingPass::kModeCount) - 1);
        RayTracingPass::PushConstants pushConstants;
        glm::mat4 inverseViewProjection(1.0f);
        if (context.camera != nullptr) {
            inverseViewProjection = glm::inverse(context.camera->ViewProjection());
            pushConstants.inverseViewProjection = inverseViewProjection;
            pushConstants.cameraPosition = glm::vec4(context.camera->Position(), 1.0f);
            pushConstants.params = glm::vec4(context.timeSeconds, context.camera->NearZ(),
                                             context.camera->FarZ(), 0.0f);
        }

        // 相机或模式变化时重新开始累积，避免历史样本造成拖影。
        const bool cameraChanged =
            std::memcmp(&inverseViewProjection, &m_rtLastInverseVP, sizeof(glm::mat4)) != 0;
        if (mode != m_rtLastMode || cameraChanged) {
            m_ptSampleCount = 0;
            m_rtLastMode = mode;
            m_rtLastInverseVP = inverseViewProjection;
        }

        // x 为已累积样本数（供路径追踪混合历史），y 为最大弹射次数。
        pushConstants.params2 = glm::vec4(static_cast<float>(m_ptSampleCount), 4.0f, 0.0f, 0.0f);
        m_rayTracingPass.Record(context.commandBuffer, context.frameIndex,
                                m_accelerationStructure.Tlas(), context.viewportExtent, mode,
                                pushConstants);
        if (mode == RayTracingPass::kModePathTracing) {
            ++m_ptSampleCount;
        }
        m_drawCallCount = 1;
        m_triangleCount = 0;
    } else if (!m_renderPaused) {
        uint32_t timestampCursor = 0;
        const uint32_t timestampBase = m_frameIndex * kTimestampCount;
        vk::vkCmdResetQueryPool(commandBuffer, m_queryPool, timestampBase, kTimestampCount);
        vk::vkCmdWriteTimestamp(commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_queryPool,
                                timestampBase + timestampCursor++);
        auto writePassTimestamp = [&]() {
            vk::vkCmdWriteTimestamp(commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_queryPool,
                                    timestampBase + timestampCursor++);
        };

        m_drawCallCount = 1; // 天空盒
        m_triangleCount = 0;

        // 剔除 / 合批与绘制由 ScenePass 负责（内部含缓存）。

        m_shadowPass.Record(*this, context);
        writePassTimestamp(); // Shadow

        // 平面反射：先渲染反射纹理，主场景的镜面材质随后采样它。
        m_scenePass.RecordReflection(*this, context);

        if (m_deferredActive) {
            // 混合延迟：G-Buffer → 贴花投影 → 全屏光照 → 透明前向叠加。
            m_scenePass.RecordGBuffer(*this, context);
            RecordDecals(context.commandBuffer, context.frameIndex);
            m_deferredPass.RecordLighting(*this, context);
            m_scenePass.RecordOverlay(*this, context);
        } else {
            m_scenePass.Record(*this, context);
        }
        writePassTimestamp(); // Scene

        m_postChain.RecordLuminance(*this, context);

        m_postChain.RecordSsr(*this, context);
        writePassTimestamp(); // SSR

        m_postChain.RecordSsgi(*this, context);
        writePassTimestamp(); // SSGI

        m_postChain.RecordSsao(*this, context);
        writePassTimestamp(); // SSAO

        m_postChain.RecordBloom(*this, context);
        writePassTimestamp(); // Bloom

        m_postChain.RecordTonemap(*this, context);
        writePassTimestamp(); // Tonemap

        m_postChain.RecordAa(*this, context);
        writePassTimestamp(); // FXAA / TAA（关闭时耗时接近 0）
    }
    {
        const VkExtent2D extent = m_swapchain.Extent();
        VkClearValue clear{};
        clear.color.float32[0] = 0.05f;
        clear.color.float32[1] = 0.06f;
        clear.color.float32[2] = 0.07f;
        clear.color.float32[3] = 1.0f;

        VkViewport viewport{};
        viewport.width = static_cast<float>(extent.width);
        viewport.height = static_cast<float>(extent.height);
        viewport.maxDepth = 1.0f;
        VkRect2D scissor{};
        scissor.extent = extent;

        VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        renderPassInfo.renderPass = m_uiRenderPass;
        renderPassInfo.framebuffer = m_uiFramebuffers[imageIndex];
        renderPassInfo.renderArea.extent = extent;
        renderPassInfo.clearValueCount = 1;
        renderPassInfo.pClearValues = &clear;

        vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
        vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
        vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
        if (m_imguiInitialized) {
            ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), commandBuffer);
        }
        vk::vkCmdEndRenderPass(commandBuffer);
    }

    // 截图回归：在命令缓冲末尾把刚渲染完的呈现图像拷到主机可见缓冲。
    if (m_capturePending && m_frameCounter >= 30) {
        const VkExtent2D captureExtent = m_swapchain.Extent();
        const VkDeviceSize captureBytes =
            static_cast<VkDeviceSize>(captureExtent.width) * captureExtent.height * 4;
        if (m_captureBufferSize < captureBytes) {
            gpu::DestroyGpuBuffer(m_context.Device(), m_captureBuffer);
            if (gpu::CreateBuffer(m_context.Device(), m_memoryProperties, captureBytes,
                                  VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                  m_captureBuffer)) {
                m_captureBufferSize = captureBytes;
            } else {
                m_captureBufferSize = 0;
            }
        }
        if (m_captureBufferSize < captureBytes) {
            m_capturePending = false;
        } else {
            const VkImage captureImage = m_swapchain.Images()[imageIndex];
            gpu::ImageBarrier(commandBuffer, captureImage, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_MEMORY_READ_BIT,
                              VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {captureExtent.width, captureExtent.height, 1};
            vk::vkCmdCopyImageToBuffer(commandBuffer, captureImage,
                                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       m_captureBuffer.buffer, 1, &region);
            gpu::ImageBarrier(commandBuffer, captureImage, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_READ_BIT, 0,
                              VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        }
    }

    vk::vkEndCommandBuffer(commandBuffer);
}

void Renderer::CheckShaderHotReload() {
    const auto now = std::chrono::steady_clock::now();
    if (now - m_lastShaderCheck < std::chrono::milliseconds(500)) {
        return;
    }
    m_lastShaderCheck = now;

    static const char* kShaderFiles[] = {"mesh.vert.spv",    "mesh.frag.spv",  "shadow.vert.spv",
                                         "shadow.frag.spv",  "sky.vert.spv",   "sky.frag.spv",
                                         "tonemap.vert.spv", "tonemap.frag.spv", "bright.frag.spv",
                                         "blur.frag.spv", "ssao.frag.spv", "ssaoBlur.frag.spv",
                                         "fxaa.frag.spv", "taa.frag.spv", "gbuffer.frag.spv",
                                         "deferred.frag.spv", "grid.vert.spv", "grid.frag.spv",
                                         "decal.vert.spv", "decal.frag.spv"};
    const size_t count = sizeof(kShaderFiles) / sizeof(kShaderFiles[0]);
    if (m_shaderTimestamps.size() != count) {
        m_shaderTimestamps.resize(count);
    }

    bool changed = false;
    for (size_t i = 0; i < count; ++i) {
        std::error_code error;
        const auto timestamp =
            std::filesystem::last_write_time(m_assetDir / "shaders" / kShaderFiles[i], error);
        if (error) {
            continue;
        }
        if (!m_shaderTimestampsValid) {
            m_shaderTimestamps[i] = timestamp;
        } else if (timestamp != m_shaderTimestamps[i]) {
            m_shaderTimestamps[i] = timestamp;
            changed = true;
        }
    }

    if (!m_shaderTimestampsValid) {
        m_shaderTimestampsValid = true;
        return;
    }
    if (!changed) {
        return;
    }

    VKE_LOG("检测到着色器更新，正在重建管线...");
    vk::vkDeviceWaitIdle(m_context.Device());
    m_pipelinesReady = false;
    DestroyPipelines(false);
    if (!CreatePipelines()) {
        VKE_ERROR("着色器热重载失败，渲染已暂停；修复后重新构建资源即可恢复");
        return;
    }
    m_pipelinesReady = true;
    VKE_LOG("着色器热重载完成");
}

void Renderer::DrawFrame(const Camera& camera, float timeSeconds) {
    if (m_context.Device() == VK_NULL_HANDLE || m_width == 0 || m_height == 0) {
        return;
    }
    ++m_frameCounter;
    CheckShaderHotReload();
    // 异步模型解析完成的结果在渲染线程应用，必须在录制命令前处理。
    PumpAssetLoads();
    // 贴图资产热重载：低频轮询，文件变化后重建对应材质槽的纹理。
    if (timeSeconds - m_lastAssetCheckTime >= 0.5) {
        m_lastAssetCheckTime = timeSeconds;
        CheckAssetHotReload();
    }
    if (!m_pipelinesReady) {
        return;
    }
    // MSAA 开关或延迟路径变化时重建渲染通道、场景附件与管线。
    if (m_settings.msaa != m_msaaRequested || m_settings.deferred != m_deferredActive) {
        RecreateScenePath();
        if (!m_pipelinesReady) {
            return;
        }
    }
    // 场景或对象发生变化时重建加速结构（单次提交并等待，仅在标脏帧发生）。
    if (m_asDirty) {
        RebuildAccelerationStructures();
    }
    // 切换抗锯齿模式时清空历史，避免把旧模式的画面混入。
    if (m_settings.aaMode != m_postChain.res.lastAaMode) {
        m_postChain.res.lastAaMode = m_settings.aaMode;
        m_postChain.res.aaHistoryValid[0] = false;
        m_postChain.res.aaHistoryValid[1] = false;
        m_postChain.res.taaWriteToHistory[0] = false;
        m_postChain.res.taaWriteToHistory[1] = false;
    }
    // 窗口尺寸变化后立即重建交换链，保证拖动缩放窗口时画面实时跟随。
    bool recreatedSwapchain = false;
    if (m_resizePending && m_width > 0 && m_height > 0) {
        m_resizePending = false;
        RecreateSwapchain();
        recreatedSwapchain = true;
    }
    if (!recreatedSwapchain) {
        // 结束连续缩放后重置，下一次缩放开始时可重新插入清屏防抖动帧。
        m_recreatedLastFrame = false;
    }

    if (m_imguiInitialized) {
        ImGui::Render();
    }

    VkDevice device = m_context.Device();
    VkFence inFlightFence = m_inFlightFences[m_frameIndex];
    vk::vkWaitForFences(device, 1, &inFlightFence, VK_TRUE, UINT64_MAX);
    // 上一轮提交已完成，回读的亮度数据可用，据此平滑更新曝光。
    UpdateAutoExposure(timeSeconds);

    // 虚拟纹理：源变化时重建，随后按上一帧反馈补传缺失页。
    if (m_vt.dirty) {
        m_vt.dirty = false;
        RebuildVirtualTextureResources();
    }
    if (VirtualTextureActive()) {
        UpdateVirtualTextureStreaming(m_frameIndex);
    }

    // UI 帧内重建后旧纹理描述符仍被本帧绘制数据引用，因此仅在无 ImGui 时兜底处理。
    if (m_viewportDirty && !m_imguiInitialized) {
        RecreateViewportResources();
    }
    if (m_queryPool != VK_NULL_HANDLE && m_context.PhysicalDeviceProperties().limits.timestampPeriod > 0.0f) {
        uint64_t results[kTimestampCount] = {};
        if (vk::vkGetQueryPoolResults(device, m_queryPool, m_frameIndex * kTimestampCount,
                                      kTimestampCount, sizeof(results), results, sizeof(uint64_t),
                                      VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            const float period = m_context.PhysicalDeviceProperties().limits.timestampPeriod;
            for (uint32_t pass = 0; pass < static_cast<uint32_t>(kGpuPassCount); ++pass) {
                m_passTimesMs[pass] =
                    static_cast<float>(results[pass + 1] - results[pass]) * period / 1.0e6f;
            }
            m_gpuFrameMs = static_cast<float>(results[kGpuPassCount] - results[0]) * period / 1.0e6f;
        }
    }

    uint32_t imageIndex = 0;
    VkResult result = vk::vkAcquireNextImageKHR(device, m_swapchain.Handle(), UINT64_MAX,
                                                m_imageAvailable[m_frameIndex], VK_NULL_HANDLE, &imageIndex);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        // 下一帧在 DrawFrame 开头按最新窗口尺寸重建交换链。
        m_resizePending = true;
        return;
    }
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        VKE_ERROR("获取交换链图像失败: %d", static_cast<int>(result));
        return;
    }

    vk::vkResetFences(device, 1, &inFlightFence);

    const bool clearOnly = m_postResizeWarmupFrames > 0;
    if (clearOnly) {
        --m_postResizeWarmupFrames;
    }

    UpdateSceneUniform(m_frameIndex, camera);

    // GPU 聚簇：场景 UBO / 光源缓冲写入后，用 compute 计算每簇光源数量与索引。
    const bool gpuCluster = m_settings.gpuClusterAssignment && m_clusterPipeline != VK_NULL_HANDLE &&
                            !clearOnly;
    m_clusterGpuActive = gpuCluster;
    m_asyncComputeActive = false;
    const bool asyncCluster =
        gpuCluster && m_settings.asyncCompute && m_context.AsyncComputeAvailable();
    if (asyncCluster) {
        // 提交失败时回退为图形命令缓冲内派发，保证本帧光照数据有效。
        m_asyncComputeActive = SubmitClusterCompute(m_frameIndex, camera);
    }

    VkCommandBuffer commandBuffer = m_commandBuffers[m_frameIndex];
    vk::vkResetCommandBuffer(commandBuffer, 0);

    FrameContext frameContext{};
    frameContext.commandBuffer = commandBuffer;
    frameContext.frameIndex = m_frameIndex;
    frameContext.imageIndex = imageIndex;
    frameContext.camera = &camera;
    frameContext.timeSeconds = timeSeconds;
    frameContext.viewportExtent = m_viewportExtent;
    frameContext.clusterDispatch = gpuCluster && !m_asyncComputeActive;
    RecordCommandBuffer(frameContext, clearOnly);

    const bool captureFrame = m_capturePending && m_frameCounter >= 30;

    VkSemaphore waitSemaphores[2] = {m_imageAvailable[m_frameIndex], VK_NULL_HANDLE};
    VkPipelineStageFlags waitStages[2] = {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT};
    uint32_t waitCount = 1;
    if (m_asyncComputeActive && m_frameIndex < m_computeFinished.size()) {
        waitSemaphores[waitCount] = m_computeFinished[m_frameIndex];
        ++waitCount;
    }

    VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submitInfo.waitSemaphoreCount = waitCount;
    submitInfo.pWaitSemaphores = waitSemaphores;
    submitInfo.pWaitDstStageMask = waitStages;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &commandBuffer;
    submitInfo.signalSemaphoreCount = 1;
    submitInfo.pSignalSemaphores = &m_renderFinished[imageIndex];

    result = vk::vkQueueSubmit(m_context.GraphicsQueue(), 1, &submitInfo, inFlightFence);
    if (result != VK_SUCCESS) {
        VKE_ERROR("提交命令缓冲失败: %d", static_cast<int>(result));
        return;
    }

    VkSwapchainKHR swapchain = m_swapchain.Handle();
    VkPresentInfoKHR presentInfo{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    presentInfo.waitSemaphoreCount = 1;
    presentInfo.pWaitSemaphores = &m_renderFinished[imageIndex];
    presentInfo.swapchainCount = 1;
    presentInfo.pSwapchains = &swapchain;
    presentInfo.pImageIndices = &imageIndex;

    result = vk::vkQueuePresentKHR(m_context.PresentQueue(), &presentInfo);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        m_resizePending = true;
    }

    if (captureFrame && m_captureBufferSize > 0 && m_capturePending) {
        vk::vkDeviceWaitIdle(device);
        void* mapped = nullptr;
        if (vk::vkMapMemory(device, m_captureBuffer.memory, 0, m_captureBufferSize, 0, &mapped) ==
            VK_SUCCESS) {
            const bool bgra = m_swapchainFormat == VK_FORMAT_B8G8R8A8_SRGB ||
                              m_swapchainFormat == VK_FORMAT_B8G8R8A8_UNORM;
            const VkExtent2D captureExtent = m_swapchain.Extent();
            WritePpm(m_capturePath, static_cast<const uint8_t*>(mapped), captureExtent.width,
                     captureExtent.height, bgra);
            vk::vkUnmapMemory(device, m_captureBuffer.memory);
            VKE_LOG("截图已保存: %s", m_capturePath.string().c_str());
        }
        m_capturePending = false;
    }

    m_frameIndex = (m_frameIndex + 1) % kMaxFramesInFlight;
}

void Renderer::RecreateSwapchain() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE || m_width == 0 || m_height == 0) {
        return;
    }

    vk::vkDeviceWaitIdle(device);

    // 尺寸未变化时无需重建，避免 present 返回 SUBOPTIMAL 后连续重复重建。
    VkSurfaceCapabilitiesKHR capabilities{};
    if (vk::vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_context.PhysicalDevice(), m_context.Surface(), &capabilities) ==
            VK_SUCCESS &&
        capabilities.currentExtent.width == m_swapchain.Extent().width &&
        capabilities.currentExtent.height == m_swapchain.Extent().height) {
        return;
    }

    // 场景离屏资源尺寸跟随编辑器视口，与交换链无关，仅重建 UI 帧缓冲。
    DestroyUiFramebuffers();

    if (!m_swapchain.Recreate(m_width, m_height)) {
        VKE_ERROR("重建交换链失败");
        return;
    }
    if (m_swapchain.Format() != m_swapchainFormat) {
        VKE_LOG("警告: 交换链格式发生变化，建议重启程序");
        m_swapchainFormat = m_swapchain.Format();
    }

    if (!CreateUiFramebuffers()) {
        VKE_ERROR("重建 UI 帧缓冲失败");
        return;
    }

    // 呈现信号量可能仍被呈现引擎使用，重建交换链时只扩容、不销毁。
    VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    while (m_renderFinished.size() < m_swapchain.ImageCount()) {
        VkSemaphore semaphore = VK_NULL_HANDLE;
        if (vk::vkCreateSemaphore(device, &semaphoreInfo, nullptr, &semaphore) != VK_SUCCESS) {
            VKE_ERROR("创建呈现信号量失败");
            return;
        }
        m_renderFinished.push_back(semaphore);
    }

    if (m_imguiInitialized) {
        ImGui_ImplVulkan_SetMinImageCount(m_swapchain.ImageCount());
    }

    // 连续拖动缩放时不再插入清屏帧（否则整个拖动过程都在清屏）；仅在一次缩放的起始帧预热。
    m_postResizeWarmupFrames = m_recreatedLastFrame ? 0 : 2;
    m_recreatedLastFrame = true;
    VKE_LOG("交换链已重建: %ux%u", m_swapchain.Extent().width, m_swapchain.Extent().height);
}

void Renderer::RecreateViewportResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        m_viewportDirty = false;
        return;
    }
    const VkResult idleResult = vk::vkDeviceWaitIdle(device);
    if (idleResult != VK_SUCCESS) {
        VKE_ERROR("重建视口资源前等待设备空闲失败: %d", static_cast<int>(idleResult));
    }
    // 资源重建完成后才切换实际视口尺寸。
    m_viewportExtent = m_pendingViewportExtent;
    VKE_LOG("重建视口资源: %ux%u", m_viewportExtent.width, m_viewportExtent.height);

    DestroyTonemapFramebuffers();
    DestroyAaResources();
    DestroyBloomResources();
    DestroySsaoResources();
    DestroySsrResources();
    DestroySsgiResources();
    DestroyPlanarReflectionResources();
    DestroyDeferredResources();
    DestroySceneResources();
    DestroyOcclusionResources();

    auto step = [](const char* name, bool ok) {
        if (!ok) {
            VKE_ERROR("重建视口资源失败: %s", name);
        }
        return ok;
    };
    if (!step("Scene", CreateSceneResources()) ||
        !step("Occlusion", CreateOcclusionResources()) ||
        (m_deferredActive && !step("Deferred", CreateDeferredResources())) ||
        !step("Bloom", CreateBloomResources()) || !step("Ssao", CreateSsaoResources()) ||
        !step("Ssr", CreateSsrResources()) || !step("Ssgi", CreateSsgiResources()) ||
        !step("PlanarReflection", CreatePlanarReflectionResources()) ||
        !step("TonemapFramebuffers", CreateTonemapFramebuffers()) ||
        !step("Aa", CreateAaResources()) || !step("BloomDescriptors", CreateBloomDescriptors()) ||
        !step("SsaoDescriptors", CreateSsaoDescriptors()) ||
        !step("SsrDescriptors", CreateSsrDescriptors()) ||
        !step("SsgiDescriptors", CreateSsgiDescriptors()) ||
        !step("PlanarReflectionDescriptors", CreatePlanarReflectionDescriptors()) ||
        !step("OitDescriptors", CreateOitDescriptors()) ||
        !step("TonemapDescriptors", CreateTonemapDescriptors()) ||
        !step("AaDescriptors", CreateAaDescriptors())) {
        return;
    }
    if (m_rayTracingPass.Enabled()) {
        // 先移除引用旧视图的 ImGui 纹理，再按新尺寸重建 RT 输出。
        DestroyRtTextureIds();
        m_rayTracingPass.CreateOutputs(m_viewportExtent);
    }
    if (m_imguiInitialized) {
        DestroyViewportTextureIds();
        CreateViewportTextureIds();
        CreateRtTextureIds();
    }
    m_viewportDirty = false;
    VKE_LOG("视口已调整为 %ux%u", m_viewportExtent.width, m_viewportExtent.height);
}

void Renderer::RecreateScenePath() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    m_msaaRequested = m_settings.msaa;
    const bool deferred = m_settings.deferred;
    // 延迟模式不支持 MSAA（需要可采样深度与单采样 G-Buffer）。
    const VkSampleCountFlagBits sampleCount =
        deferred ? VK_SAMPLE_COUNT_1_BIT : ChooseSampleCount(m_msaaRequested);
    if (deferred == m_deferredActive && sampleCount == m_sampleCount) {
        if (!deferred && sampleCount == m_sampleCount &&
            m_msaaRequested != (m_sampleCount > VK_SAMPLE_COUNT_1_BIT)) {
            VKE_LOG("当前硬件不支持请求的 MSAA 级别，保持 %ux",
                    static_cast<uint32_t>(m_sampleCount));
        }
        return;
    }

    vk::vkDeviceWaitIdle(device);
    m_pipelinesReady = false;

    DestroyPipelines(false);
    DestroyDeferredResources();
    DestroySceneResources();
    if (m_sceneRenderPass != VK_NULL_HANDLE) {
        vk::vkDestroyRenderPass(device, m_sceneRenderPass, nullptr);
        m_sceneRenderPass = VK_NULL_HANDLE;
    }
    m_sampleCount = sampleCount;
    m_deferredActive = deferred;

    // 重建场景附件后，引用 HDR 解决纹理 / 深度的描述符必须同步更新。
    if (!CreateSceneRenderPass() || !CreateSceneResources() ||
        (m_deferredActive && !CreateDeferredResources()) || !CreateOitDescriptors() ||
        !CreatePipelines() ||
        !CreateBloomDescriptors() || !CreateSsaoDescriptors() || !CreateSsrDescriptors() ||
        !CreateSsgiDescriptors() || !CreateTonemapDescriptors() || !CreateAaDescriptors()) {
        VKE_ERROR("重建场景渲染资源失败");
        return;
    }
    m_pipelinesReady = true;
    VKE_LOG("场景渲染路径: %s（%ux 采样）", m_deferredActive ? "延迟" : "前向",
            static_cast<uint32_t>(m_sampleCount));
}

void Renderer::OnResize(uint32_t width, uint32_t height) {
    m_width = width;
    m_height = height;
    m_resizePending = true;
}


void Renderer::WaitIdle() {
    if (m_context.Device() != VK_NULL_HANDLE) {
        vk::vkDeviceWaitIdle(m_context.Device());
    }
}

void Renderer::SetCapturePath(const std::filesystem::path& path) {
    m_capturePath = path;
    m_capturePending = !path.empty();
    // 第 30 帧截图：此时资产、虚拟纹理与自动曝光都已稳定。
    m_frameCounter = 0;
}

void Renderer::Shutdown() {
    // 先停止后台加载线程，避免其访问即将销毁的资产缓存。
    StopAssetWorker();
    // 退出时落盘资产 GUID，避免本次会话新登记的资产丢失引用。
    m_assets.Save();
    VkDevice device = m_context.Device();
    if (device != VK_NULL_HANDLE) {
        vk::vkDeviceWaitIdle(device);
    }

    DestroyAssetPreviews();
    DestroyRtTextureIds();
    ShutdownImGui();
    m_accelerationStructure.Shutdown();
    m_rayTracingPass.Shutdown();

    if (device != VK_NULL_HANDLE) {
        if (m_queryPool != VK_NULL_HANDLE) {
            vk::vkDestroyQueryPool(device, m_queryPool, nullptr);
            m_queryPool = VK_NULL_HANDLE;
        }
        gpu::DestroyGpuBuffer(device, m_captureBuffer);
        m_captureBufferSize = 0;
    }

    DestroySyncObjects();
    DestroyVirtualTextureResources();
    DestroyGpuDrivenResources();
    DestroyClusterComputeResources();
    // 先落盘缓存，再销毁管线；缓存文件可供下次启动复用。
    SavePipelineCache();
    DestroyPipelines();
    if (device != VK_NULL_HANDLE && m_pipelineCache != VK_NULL_HANDLE) {
        vk::vkDestroyPipelineCache(device, m_pipelineCache, nullptr);
        m_pipelineCache = VK_NULL_HANDLE;
    }
    DestroyMeshes();
    DestroyMaterials();
    DestroyBindlessMaterialResources();
    DestroySceneUniformBuffers();
    DestroyIblResources();
    DestroyDescriptors();

    DestroyUiFramebuffers();
    DestroyTonemapFramebuffers();
    DestroyAaResources();
    DestroyBloomResources();
    DestroySsaoResources();
    DestroySsrResources();
    DestroySsgiResources();
    DestroyShadowResources();
    DestroyLuminanceResources();
    DestroyPlanarReflectionResources();
    DestroyDeferredResources();
    DestroySceneResources();
    DestroyOcclusionResources();

    if (device != VK_NULL_HANDLE) {
        if (m_commandPool != VK_NULL_HANDLE) {
            vk::vkDestroyCommandPool(device, m_commandPool, nullptr);
            m_commandPool = VK_NULL_HANDLE;
        }
        m_commandBuffers.clear();

        if (m_sceneRenderPass != VK_NULL_HANDLE) {
            vk::vkDestroyRenderPass(device, m_sceneRenderPass, nullptr);
            m_sceneRenderPass = VK_NULL_HANDLE;
        }
        if (m_tonemapRenderPass != VK_NULL_HANDLE) {
            vk::vkDestroyRenderPass(device, m_tonemapRenderPass, nullptr);
            m_tonemapRenderPass = VK_NULL_HANDLE;
        }
        if (m_shadowRenderPass != VK_NULL_HANDLE) {
            vk::vkDestroyRenderPass(device, m_shadowRenderPass, nullptr);
            m_shadowRenderPass = VK_NULL_HANDLE;
        }
        if (m_postRenderPass != VK_NULL_HANDLE) {
            vk::vkDestroyRenderPass(device, m_postRenderPass, nullptr);
            m_postRenderPass = VK_NULL_HANDLE;
        }
        if (m_bloomUpRenderPass != VK_NULL_HANDLE) {
            vk::vkDestroyRenderPass(device, m_bloomUpRenderPass, nullptr);
            m_bloomUpRenderPass = VK_NULL_HANDLE;
        }
        if (m_uiRenderPass != VK_NULL_HANDLE) {
            vk::vkDestroyRenderPass(device, m_uiRenderPass, nullptr);
            m_uiRenderPass = VK_NULL_HANDLE;
        }
        if (m_luminanceRenderPass != VK_NULL_HANDLE) {
            vk::vkDestroyRenderPass(device, m_luminanceRenderPass, nullptr);
            m_luminanceRenderPass = VK_NULL_HANDLE;
        }
        if (m_gbufferRenderPass != VK_NULL_HANDLE) {
            vk::vkDestroyRenderPass(device, m_gbufferRenderPass, nullptr);
            m_gbufferRenderPass = VK_NULL_HANDLE;
        }
        if (m_decalRenderPass != VK_NULL_HANDLE) {
            vk::vkDestroyRenderPass(device, m_decalRenderPass, nullptr);
            m_decalRenderPass = VK_NULL_HANDLE;
        }
        if (m_deferredLightRenderPass != VK_NULL_HANDLE) {
            vk::vkDestroyRenderPass(device, m_deferredLightRenderPass, nullptr);
            m_deferredLightRenderPass = VK_NULL_HANDLE;
        }
        if (m_deferredOverlayRenderPass != VK_NULL_HANDLE) {
            vk::vkDestroyRenderPass(device, m_deferredOverlayRenderPass, nullptr);
            m_deferredOverlayRenderPass = VK_NULL_HANDLE;
        }
        if (m_reflectionRenderPass != VK_NULL_HANDLE) {
            vk::vkDestroyRenderPass(device, m_reflectionRenderPass, nullptr);
            m_reflectionRenderPass = VK_NULL_HANDLE;
        }
        if (m_occlusionRenderPass != VK_NULL_HANDLE) {
            vk::vkDestroyRenderPass(device, m_occlusionRenderPass, nullptr);
            m_occlusionRenderPass = VK_NULL_HANDLE;
        }
        if (m_oitRenderPass != VK_NULL_HANDLE) {
            vk::vkDestroyRenderPass(device, m_oitRenderPass, nullptr);
            m_oitRenderPass = VK_NULL_HANDLE;
        }
    }

    m_swapchain.Shutdown();
    m_context.Shutdown();
}

} // namespace vke
