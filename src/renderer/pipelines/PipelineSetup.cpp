#include "renderer/Renderer.h"

#include "core/Log.h"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <vector>

namespace vke {
namespace {

// 读取 SPIR-V 二进制文件（管线创建专用）。
bool ReadFileBytes(const std::filesystem::path& path, std::vector<char>& out) {
    std::ifstream file(path, std::ios::ate | std::ios::binary);
    if (!file.is_open()) {
        VKE_ERROR("无法打开文件: %ls", path.c_str());
        return false;
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        VKE_ERROR("文件为空: %ls", path.c_str());
        return false;
    }
    out.resize(static_cast<size_t>(size));
    file.seekg(0, std::ios::beg);
    file.read(out.data(), size);
    return true;
}

} // namespace

// 描述符布局、管线布局、图形管线与采样器的构建 / 销毁。
// 这些状态由 Renderer 持有，集中在此文件便于与渲染通道的资源代码分离。

bool Renderer::CreateDescriptorSetLayouts() {
    {
        VkDescriptorSetLayoutBinding bindings[15]{};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        for (uint32_t i = 1; i < 5; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        // 实例矩阵存储缓冲，顶点着色器按 gl_InstanceIndex 读取。
        bindings[5].binding = 5;
        bindings[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[5].descriptorCount = 1;
        bindings[5].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        // Clustered 光照：光源数组、每簇光源数量、每簇光源索引。
        for (uint32_t i = 6; i < 9; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        // 聚光/点光阴影矩阵（顶点/片段）与阴影图数组（片段）。
        bindings[9].binding = 9;
        bindings[9].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[9].descriptorCount = 1;
        bindings[9].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        bindings[10].binding = 10;
        bindings[10].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[10].descriptorCount = 1;
        bindings[10].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        // 平面反射结果（屏幕空间采样）。
        bindings[11].binding = 11;
        bindings[11].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[11].descriptorCount = 1;
        bindings[11].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        // 虚拟纹理：12 物理图集 / 13 页表 / 14 缺失页反馈。
        bindings[12].binding = 12;
        bindings[12].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[12].descriptorCount = 1;
        bindings[12].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        bindings[13].binding = 13;
        bindings[13].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[13].descriptorCount = 1;
        bindings[13].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        bindings[14].binding = 14;
        bindings[14].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[14].descriptorCount = 1;
        bindings[14].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

        VkDescriptorSetLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        createInfo.bindingCount = 15;
        createInfo.pBindings = bindings;
        VKE_VK_CHECK(
            vk::vkCreateDescriptorSetLayout(m_context.Device(), &createInfo, nullptr, &m_sceneSetLayout));
    }
    {
        // Bindless 材质：0 贴图数组（每个材质 3 个槽位）/ 1 材质存储缓冲。
        VkDescriptorSetLayoutBinding bindings[2]{};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[0].descriptorCount = kMaterialTextureSlots;
        bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        bindings[1].binding = 1;
        bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[1].descriptorCount = 1;
        bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

        VkDescriptorSetLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        createInfo.bindingCount = 2;
        createInfo.pBindings = bindings;
        VKE_VK_CHECK(vk::vkCreateDescriptorSetLayout(m_context.Device(), &createInfo, nullptr,
                                                     &m_materialSetLayout));
    }
    {
        // 0 HDR / 1 Bloom / 2 AO / 3 SSR / 4 深度 / 5 场景 UBO / 6 SSGI / 7 皮肤掩码 / 8 材质掩码
        VkDescriptorSetLayoutBinding bindings[9]{};
        for (uint32_t i = 0; i < 5; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        bindings[5].binding = 5;
        bindings[5].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        bindings[5].descriptorCount = 1;
        bindings[5].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        bindings[6].binding = 6;
        bindings[6].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[6].descriptorCount = 1;
        bindings[6].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        bindings[7].binding = 7;
        bindings[7].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[7].descriptorCount = 1;
        bindings[7].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        bindings[8].binding = 8;
        bindings[8].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[8].descriptorCount = 1;
        bindings[8].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

        VkDescriptorSetLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        createInfo.bindingCount = 9;
        createInfo.pBindings = bindings;
        VKE_VK_CHECK(
            vk::vkCreateDescriptorSetLayout(m_context.Device(), &createInfo, nullptr, &m_tonemapSetLayout));
    }
    {
        VkDescriptorSetLayoutBinding binding{};
        binding.binding = 0;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        binding.descriptorCount = 1;
        binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

        VkDescriptorSetLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        createInfo.bindingCount = 1;
        createInfo.pBindings = &binding;
        VKE_VK_CHECK(
            vk::vkCreateDescriptorSetLayout(m_context.Device(), &createInfo, nullptr, &m_postSetLayout));
    }
    {
        // SSAO：0 场景 UBO / 1 深度 / 2 AO 输入 / 3 G-Buffer 法线（延迟模式）。
        VkDescriptorSetLayoutBinding bindings[4]{};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        for (uint32_t i = 1; i < 4; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }

        VkDescriptorSetLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        createInfo.bindingCount = 4;
        createInfo.pBindings = bindings;
        VKE_VK_CHECK(
            vk::vkCreateDescriptorSetLayout(m_context.Device(), &createInfo, nullptr, &m_ssaoSetLayout));
    }
    {
        // SSR：0 场景 UBO / 1 深度 / 2 场景 HDR / 3 G-Buffer 法线+粗糙度。
        VkDescriptorSetLayoutBinding bindings[4]{};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        for (uint32_t i = 1; i < 4; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }

        VkDescriptorSetLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        createInfo.bindingCount = 4;
        createInfo.pBindings = bindings;
        VKE_VK_CHECK(
            vk::vkCreateDescriptorSetLayout(m_context.Device(), &createInfo, nullptr, &m_ssrSetLayout));
    }
    {
        // SSGI：0 场景 UBO / 1 深度 / 2 场景 HDR / 3 G-Buffer 法线 / 4 G-Buffer 反照率。
        VkDescriptorSetLayoutBinding bindings[5]{};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        for (uint32_t i = 1; i < 5; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }

        VkDescriptorSetLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        createInfo.bindingCount = 5;
        createInfo.pBindings = bindings;
        VKE_VK_CHECK(
            vk::vkCreateDescriptorSetLayout(m_context.Device(), &createInfo, nullptr, &m_ssgiSetLayout));
    }
    {
        // 抗锯齿：0 当前帧 / 1 TAA 历史帧 / 2 深度（重投影）/ 3 场景 UBO。
        VkDescriptorSetLayoutBinding bindings[4]{};
        for (uint32_t i = 0; i < 3; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        bindings[3].binding = 3;
        bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        bindings[3].descriptorCount = 1;
        bindings[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

        VkDescriptorSetLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        createInfo.bindingCount = 4;
        createInfo.pBindings = bindings;
        VKE_VK_CHECK(
            vk::vkCreateDescriptorSetLayout(m_context.Device(), &createInfo, nullptr, &m_aaSetLayout));
    }
    {
        // 阴影通道实例矩阵（set = 1）。
        VkDescriptorSetLayoutBinding binding{};
        binding.binding = 0;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        binding.descriptorCount = 1;
        binding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;

        VkDescriptorSetLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        createInfo.bindingCount = 1;
        createInfo.pBindings = &binding;
        VKE_VK_CHECK(vk::vkCreateDescriptorSetLayout(m_context.Device(), &createInfo, nullptr,
                                                     &m_shadowInstanceSetLayout));
    }
    {
        // 延迟光照采样 G-Buffer：0 反照率 / 1 法线粗糙度 / 2 自发光 / 3 深度 / 4 材质A / 5 材质B。
        VkDescriptorSetLayoutBinding bindings[6]{};
        for (uint32_t i = 0; i < 6; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }

        VkDescriptorSetLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        createInfo.bindingCount = 6;
        createInfo.pBindings = bindings;
        VKE_VK_CHECK(vk::vkCreateDescriptorSetLayout(m_context.Device(), &createInfo, nullptr,
                                                     &m_gbufferSetLayout));
    }
    {
        // 延迟贴花专用：set 2 只放场景深度（texelFetch 采样）。
        VkDescriptorSetLayoutBinding binding{};
        binding.binding = 0;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        binding.descriptorCount = 1;
        binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

        VkDescriptorSetLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        createInfo.bindingCount = 1;
        createInfo.pBindings = &binding;
        VKE_VK_CHECK(vk::vkCreateDescriptorSetLayout(m_context.Device(), &createInfo, nullptr,
                                                     &m_decalSetLayout));
    }
    {
        // OIT 合成：0 累积颜色矩 / 1 透射率，均为 subpass input。
        VkDescriptorSetLayoutBinding bindings[2]{};
        for (uint32_t i = 0; i < 2; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }

        VkDescriptorSetLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        createInfo.bindingCount = 2;
        createInfo.pBindings = bindings;
        VKE_VK_CHECK(vk::vkCreateDescriptorSetLayout(m_context.Device(), &createInfo, nullptr,
                                                     &m_oitSetLayout));
    }
    return true;
}

bool Renderer::CreatePipelineLayouts() {
    {
        VkDescriptorSetLayout layouts[2] = {m_sceneSetLayout, m_materialSetLayout};
        // Bindless 材质索引通过推入常量传给每个绘制。
        VkPushConstantRange pushConstant{};
        pushConstant.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        pushConstant.size = sizeof(MaterialPushConstants);

        VkPipelineLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        createInfo.setLayoutCount = 2;
        createInfo.pSetLayouts = layouts;
        createInfo.pushConstantRangeCount = 1;
        createInfo.pPushConstantRanges = &pushConstant;
        VKE_VK_CHECK(vk::vkCreatePipelineLayout(m_context.Device(), &createInfo, nullptr,
                                                &m_meshPipelineLayout));
    }
    {
        VkDescriptorSetLayout layouts[3] = {m_sceneSetLayout, m_materialSetLayout, m_decalSetLayout};
        VkPushConstantRange pushConstant{};
        pushConstant.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        pushConstant.size = sizeof(DecalPushConstants);

        VkPipelineLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        createInfo.setLayoutCount = 3;
        createInfo.pSetLayouts = layouts;
        createInfo.pushConstantRangeCount = 1;
        createInfo.pPushConstantRanges = &pushConstant;
        VKE_VK_CHECK(vk::vkCreatePipelineLayout(m_context.Device(), &createInfo, nullptr,
                                                &m_decalPipelineLayout));
    }
    {
        VkDescriptorSetLayout layouts[3] = {m_sceneSetLayout, m_shadowInstanceSetLayout,
                                            m_materialSetLayout};
        VkPushConstantRange pushConstant{};
        pushConstant.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        pushConstant.size = sizeof(ShadowPushConstants);

        VkPipelineLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        createInfo.setLayoutCount = 3;
        createInfo.pSetLayouts = layouts;
        createInfo.pushConstantRangeCount = 1;
        createInfo.pPushConstantRanges = &pushConstant;
        VKE_VK_CHECK(vk::vkCreatePipelineLayout(m_context.Device(), &createInfo, nullptr,
                                                &m_shadowPipelineLayout));
    }
    {
        VkDescriptorSetLayout layouts[1] = {m_sceneSetLayout};
        VkPipelineLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        createInfo.setLayoutCount = 1;
        createInfo.pSetLayouts = layouts;
        VKE_VK_CHECK(
            vk::vkCreatePipelineLayout(m_context.Device(), &createInfo, nullptr, &m_skyPipelineLayout));
    }
    {
        VkDescriptorSetLayout layouts[1] = {m_tonemapSetLayout};
        VkPushConstantRange pushConstant{};
        pushConstant.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        pushConstant.size = sizeof(TonemapPushConstants);

        VkPipelineLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        createInfo.setLayoutCount = 1;
        createInfo.pSetLayouts = layouts;
        createInfo.pushConstantRangeCount = 1;
        createInfo.pPushConstantRanges = &pushConstant;
        VKE_VK_CHECK(vk::vkCreatePipelineLayout(m_context.Device(), &createInfo, nullptr,
                                                &m_tonemapPipelineLayout));
    }
    {
        VkDescriptorSetLayout layouts[1] = {m_postSetLayout};
        VkPushConstantRange pushConstant{};
        pushConstant.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        pushConstant.size = sizeof(BloomPushConstants);

        VkPipelineLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        createInfo.setLayoutCount = 1;
        createInfo.pSetLayouts = layouts;
        createInfo.pushConstantRangeCount = 1;
        createInfo.pPushConstantRanges = &pushConstant;
        VKE_VK_CHECK(vk::vkCreatePipelineLayout(m_context.Device(), &createInfo, nullptr,
                                                &m_bloomPipelineLayout));
    }
    {
        VkDescriptorSetLayout layouts[1] = {m_ssaoSetLayout};
        VkPushConstantRange pushConstant{};
        pushConstant.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        pushConstant.size = sizeof(SsaoPushConstants);

        VkPipelineLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        createInfo.setLayoutCount = 1;
        createInfo.pSetLayouts = layouts;
        createInfo.pushConstantRangeCount = 1;
        createInfo.pPushConstantRanges = &pushConstant;
        VKE_VK_CHECK(vk::vkCreatePipelineLayout(m_context.Device(), &createInfo, nullptr,
                                                &m_ssaoPipelineLayout));
    }
    {
        VkDescriptorSetLayout layouts[1] = {m_ssrSetLayout};
        VkPushConstantRange pushConstant{};
        pushConstant.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        pushConstant.size = sizeof(SsrPushConstants);

        VkPipelineLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        createInfo.setLayoutCount = 1;
        createInfo.pSetLayouts = layouts;
        createInfo.pushConstantRangeCount = 1;
        createInfo.pPushConstantRanges = &pushConstant;
        VKE_VK_CHECK(vk::vkCreatePipelineLayout(m_context.Device(), &createInfo, nullptr,
                                                &m_ssrPipelineLayout));
    }
    {
        VkDescriptorSetLayout layouts[1] = {m_ssgiSetLayout};
        VkPushConstantRange pushConstant{};
        pushConstant.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        pushConstant.size = sizeof(SsgiPushConstants);

        VkPipelineLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        createInfo.setLayoutCount = 1;
        createInfo.pSetLayouts = layouts;
        createInfo.pushConstantRangeCount = 1;
        createInfo.pPushConstantRanges = &pushConstant;
        VKE_VK_CHECK(vk::vkCreatePipelineLayout(m_context.Device(), &createInfo, nullptr,
                                                &m_ssgiPipelineLayout));
    }
    {
        VkDescriptorSetLayout layouts[1] = {m_aaSetLayout};
        VkPushConstantRange pushConstant{};
        pushConstant.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        pushConstant.size = sizeof(AaPushConstants);

        VkPipelineLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        createInfo.setLayoutCount = 1;
        createInfo.pSetLayouts = layouts;
        createInfo.pushConstantRangeCount = 1;
        createInfo.pPushConstantRanges = &pushConstant;
        VKE_VK_CHECK(vk::vkCreatePipelineLayout(m_context.Device(), &createInfo, nullptr,
                                                &m_aaPipelineLayout));
    }
    {
        // 延迟光照：set0 场景资源，set1 G-Buffer，无推入常量。
        VkDescriptorSetLayout layouts[2] = {m_sceneSetLayout, m_gbufferSetLayout};
        VkPipelineLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        createInfo.setLayoutCount = 2;
        createInfo.pSetLayouts = layouts;
        VKE_VK_CHECK(vk::vkCreatePipelineLayout(m_context.Device(), &createInfo, nullptr,
                                                &m_deferredPipelineLayout));
    }
    {
        // OIT 合成：只有输入附件描述符集，无推入常量。
        VkDescriptorSetLayout layouts[1] = {m_oitSetLayout};
        VkPipelineLayoutCreateInfo createInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        createInfo.setLayoutCount = 1;
        createInfo.pSetLayouts = layouts;
        VKE_VK_CHECK(vk::vkCreatePipelineLayout(m_context.Device(), &createInfo, nullptr,
                                                &m_oitPipelineLayout));
    }
    return true;
}

bool Renderer::CreateGraphicsPipeline(const char* vertexShader, const char* fragmentShader,
                                      VkPipelineLayout layout, VkRenderPass renderPass,
                                      VkSampleCountFlagBits samples,
                                      const VkVertexInputBindingDescription* binding,
                                      const VkVertexInputAttributeDescription* attributes,
                                      uint32_t attributeCount, bool depthTest, bool depthWrite, bool cullBack,
                                      bool wireframe, bool depthBias, bool alphaBlend, VkPipeline* outPipeline,
                                      bool additiveBlend, uint32_t colorAttachmentCount,
                                      VkPrimitiveTopology topology, bool oitBlend, uint32_t subpass) {
    const std::filesystem::path shaderDir = m_assetDir / "shaders";

    std::vector<char> vertexCode;
    std::vector<char> fragmentCode;
    if (!ReadFileBytes(shaderDir / vertexShader, vertexCode) ||
        !ReadFileBytes(shaderDir / fragmentShader, fragmentCode)) {
        return false;
    }
    if (vertexCode.size() % 4 != 0 || fragmentCode.size() % 4 != 0) {
        VKE_ERROR("SPIR-V 文件大小无效");
        return false;
    }

    VkShaderModule vertexModule = VK_NULL_HANDLE;
    VkShaderModule fragmentModule = VK_NULL_HANDLE;

    VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    moduleInfo.codeSize = vertexCode.size();
    moduleInfo.pCode = reinterpret_cast<const uint32_t*>(vertexCode.data());
    VKE_VK_CHECK(vk::vkCreateShaderModule(m_context.Device(), &moduleInfo, nullptr, &vertexModule));

    moduleInfo.codeSize = fragmentCode.size();
    moduleInfo.pCode = reinterpret_cast<const uint32_t*>(fragmentCode.data());
    if (vk::vkCreateShaderModule(m_context.Device(), &moduleInfo, nullptr, &fragmentModule) != VK_SUCCESS) {
        vk::vkDestroyShaderModule(m_context.Device(), vertexModule, nullptr);
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertexModule;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragmentModule;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    if (binding != nullptr) {
        vertexInput.vertexBindingDescriptionCount = 1;
        vertexInput.pVertexBindingDescriptions = binding;
        vertexInput.vertexAttributeDescriptionCount = attributeCount;
        vertexInput.pVertexAttributeDescriptions = attributes;
    }

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    inputAssembly.topology = topology;

    VkViewport viewport{};
    viewport.width = static_cast<float>(m_swapchain.Extent().width);
    viewport.height = static_cast<float>(m_swapchain.Extent().height);
    viewport.maxDepth = 1.0f;

    VkRect2D scissor{};
    scissor.extent = m_swapchain.Extent();

    VkPipelineViewportStateCreateInfo viewportState{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewportState.viewportCount = 1;
    viewportState.pViewports = &viewport;
    viewportState.scissorCount = 1;
    viewportState.pScissors = &scissor;

    VkPipelineRasterizationStateCreateInfo rasterization{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rasterization.polygonMode = wireframe ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    rasterization.cullMode = (cullBack && !wireframe) ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterization.lineWidth = 1.0f;
    rasterization.depthBiasEnable = depthBias ? VK_TRUE : VK_FALSE;
    rasterization.depthBiasConstantFactor = depthBias ? 1.5f : 0.0f;
    rasterization.depthBiasSlopeFactor = depthBias ? 2.0f : 0.0f;

    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = samples;

    VkPipelineDepthStencilStateCreateInfo depthStencil{
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depthStencil.depthTestEnable = depthTest ? VK_TRUE : VK_FALSE;
    depthStencil.depthWriteEnable = depthWrite ? VK_TRUE : VK_FALSE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS;

    const bool hasColorAttachment =
        renderPass != m_shadowRenderPass && renderPass != m_occlusionRenderPass;
    VkPipelineColorBlendAttachmentState blendAttachments[5]{};
    VkPipelineColorBlendAttachmentState* blendAttachment = &blendAttachments[0];
    blendAttachment->colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    blendAttachment->blendEnable = (alphaBlend || additiveBlend || oitBlend) ? VK_TRUE : VK_FALSE;
    if (oitBlend) {
        // WBOIT 累积：attachment 0 颜色矩逐片元相加，attachment 1 透射率相乘。
        blendAttachment->srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment->dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment->colorBlendOp = VK_BLEND_OP_ADD;
        blendAttachment->srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment->dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment->alphaBlendOp = VK_BLEND_OP_ADD;
        blendAttachments[1] = blendAttachments[0];
        // 透射率：dst = dst * (1 - src)，多次透明叠加得到 Π(1-α)。
        blendAttachments[1].srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
        blendAttachments[1].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        blendAttachments[1].srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blendAttachments[1].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        colorAttachmentCount = 2;
    } else if (additiveBlend) {
        // 叠加混合：用于 Bloom 上采样逐级累加。
        blendAttachment->srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment->dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment->colorBlendOp = VK_BLEND_OP_ADD;
        blendAttachment->srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment->dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment->alphaBlendOp = VK_BLEND_OP_ADD;
    } else {
        blendAttachment->srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blendAttachment->dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment->colorBlendOp = VK_BLEND_OP_ADD;
        blendAttachment->srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment->dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment->alphaBlendOp = VK_BLEND_OP_ADD;
    }
    // G-Buffer 等多颜色附件管线复用同一份混合状态（OIT 前两个附件已单独设置）。
    for (uint32_t i = oitBlend ? 2u : 1u; i < colorAttachmentCount; ++i) {
        blendAttachments[i] = blendAttachments[0];
    }
    VkPipelineColorBlendStateCreateInfo colorBlend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    colorBlend.attachmentCount = hasColorAttachment ? colorAttachmentCount : 0u;
    colorBlend.pAttachments = hasColorAttachment ? blendAttachments : nullptr;

    const VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;

    VkGraphicsPipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterization;
    pipelineInfo.pMultisampleState = &multisample;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlend;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = layout;
    pipelineInfo.renderPass = renderPass;
    pipelineInfo.subpass = subpass;

    const VkResult result = vk::vkCreateGraphicsPipelines(m_context.Device(), m_pipelineCache, 1,
                                                          &pipelineInfo, nullptr, outPipeline);

    vk::vkDestroyShaderModule(m_context.Device(), vertexModule, nullptr);
    vk::vkDestroyShaderModule(m_context.Device(), fragmentModule, nullptr);

    if (result != VK_SUCCESS) {
        VKE_ERROR("创建管线失败 (%s): %d", vertexShader, static_cast<int>(result));
        return false;
    }
    return true;
}

bool Renderer::CreatePipelines() {
    VkVertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = sizeof(GpuVertex);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    VkVertexInputAttributeDescription attributes[4]{};
    attributes[0].location = 0;
    attributes[0].format = VK_FORMAT_R32G32B32_SFLOAT;
    attributes[0].offset = offsetof(GpuVertex, position);
    attributes[1].location = 1;
    attributes[1].format = VK_FORMAT_R8G8B8A8_UNORM;
    attributes[1].offset = offsetof(GpuVertex, packedColor);
    attributes[2].location = 2;
    attributes[2].format = VK_FORMAT_R16G16_SNORM;
    attributes[2].offset = offsetof(GpuVertex, packedNormal);
    attributes[3].location = 3;
    attributes[3].format = VK_FORMAT_R16G16_SFLOAT;
    attributes[3].offset = offsetof(GpuVertex, packedUV);

    if (!CreateGraphicsPipeline("mesh.vert.spv", "mesh.frag.spv", m_meshPipelineLayout, m_sceneRenderPass,
                                m_sampleCount, &binding, attributes, 4, true, true, true, false, false,
                                false, &m_meshPipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("mesh.vert.spv", "mesh.frag.spv", m_meshPipelineLayout, m_sceneRenderPass,
                                m_sampleCount, &binding, attributes, 4, true, true, false, false, false,
                                false, &m_meshDoubleSidedPipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("mesh.vert.spv", "mesh.frag.spv", m_meshPipelineLayout, m_sceneRenderPass,
                                m_sampleCount, &binding, attributes, 4, true, false, false, false, false,
                                true, &m_transparentPipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("mesh.vert.spv", "mesh.frag.spv", m_meshPipelineLayout, m_sceneRenderPass,
                                m_sampleCount, &binding, attributes, 4, true, true, false, true, false,
                                false, &m_wireframePipeline)) {
        return false;
    }
    // 遮挡剔除深度预通道：复用网格管线布局，无颜色附件，仅写深度。
    if (!CreateGraphicsPipeline("mesh.vert.spv", "mesh.frag.spv", m_meshPipelineLayout,
                                m_occlusionRenderPass, VK_SAMPLE_COUNT_1_BIT, &binding, attributes, 4,
                                true, true, true, false, false, false, &m_occlusionPipeline)) {
        return false;
    }
    // 平面反射：镜像相机的视图矩阵行列式为负，需要关闭背面剔除，
    // 否则原本的正面会被当成背面剔除掉。
    if (!CreateGraphicsPipeline("mesh.vert.spv", "mesh.frag.spv", m_meshPipelineLayout,
                                m_reflectionRenderPass, VK_SAMPLE_COUNT_1_BIT, &binding, attributes,
                                4, true, true, false, false, false, false, &m_reflectionPipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("sky.vert.spv", "sky.frag.spv", m_skyPipelineLayout,
                                m_reflectionRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr, 0,
                                false, false, false, false, false, false,
                                &m_reflectionSkyPipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("sky.vert.spv", "sky.frag.spv", m_skyPipelineLayout, m_sceneRenderPass,
                                m_sampleCount, nullptr, nullptr, 0, false, false, false, false, false,
                                false, &m_skyPipeline)) {
        return false;
    }

    // 阴影通道不做背面剔除：镂空面板、植被卡片等薄片几何是双面的，
    // 光源从背面照射时若剔除会导致阴影丢失。
    VkVertexInputAttributeDescription shadowAttributes[2] = {attributes[0], attributes[3]};
    if (!CreateGraphicsPipeline("shadow.vert.spv", "shadow.frag.spv", m_shadowPipelineLayout,
                                m_shadowRenderPass, VK_SAMPLE_COUNT_1_BIT, &binding, shadowAttributes, 2,
                                true, true, false, false, true, false, &m_shadowPipeline)) {
        return false;
    }
    // 亮度统计通道：复用色调映射描述符（binding 0 为 HDR 结果）与管线布局。
    if (!CreateGraphicsPipeline("tonemap.vert.spv", "luminance.frag.spv", m_tonemapPipelineLayout,
                                m_luminanceRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr, 0, false,
                                false, false, false, false, false, &m_luminancePipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("tonemap.vert.spv", "tonemap.frag.spv", m_tonemapPipelineLayout,
                                m_tonemapRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr, 0, false,
                                false, false, false, false, false, &m_tonemapPipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("tonemap.vert.spv", "bright.frag.spv", m_bloomPipelineLayout,
                                m_postRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr, 0, false,
                                false, false, false, false, false, &m_brightPipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("tonemap.vert.spv", "down.frag.spv", m_bloomPipelineLayout,
                                m_postRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr, 0, false,
                                false, false, false, false, false, &m_bloomDownPipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("tonemap.vert.spv", "up.frag.spv", m_bloomPipelineLayout,
                                m_bloomUpRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr, 0, false,
                                false, false, false, false, false, &m_bloomUpPipeline, true)) {
        return false;
    }
    if (!CreateGraphicsPipeline("tonemap.vert.spv", "ssao.frag.spv", m_ssaoPipelineLayout,
                                m_postRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr, 0, false,
                                false, false, false, false, false, &m_ssaoPipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("tonemap.vert.spv", "ssaoBlur.frag.spv", m_ssaoPipelineLayout,
                                m_postRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr, 0, false,
                                false, false, false, false, false, &m_ssaoBlurPipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("tonemap.vert.spv", "ssr.frag.spv", m_ssrPipelineLayout,
                                m_postRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr, 0, false,
                                false, false, false, false, false, &m_ssrPipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("tonemap.vert.spv", "ssgi.frag.spv", m_ssgiPipelineLayout,
                                m_postRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr, 0, false,
                                false, false, false, false, false, &m_ssgiPipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("tonemap.vert.spv", "fxaa.frag.spv", m_aaPipelineLayout,
                                m_tonemapRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr, 0, false,
                                false, false, false, false, false, &m_fxaaPipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("tonemap.vert.spv", "taa.frag.spv", m_aaPipelineLayout,
                                m_tonemapRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr, 0, false,
                                false, false, false, false, false, &m_taaPipeline)) {
        return false;
    }

    // 混合延迟：G-Buffer 不透明/双面、全屏光照与透明叠加。
    if (!CreateGraphicsPipeline("mesh.vert.spv", "gbuffer.frag.spv", m_meshPipelineLayout,
                                m_gbufferRenderPass, VK_SAMPLE_COUNT_1_BIT, &binding, attributes, 4,
                                true, true, true, false, false, false, &m_gbufferPipeline, false, 5)) {
        return false;
    }
    if (!CreateGraphicsPipeline("mesh.vert.spv", "gbuffer.frag.spv", m_meshPipelineLayout,
                                m_gbufferRenderPass, VK_SAMPLE_COUNT_1_BIT, &binding, attributes, 4,
                                true, true, false, false, false, false, &m_gbufferDoubleSidedPipeline,
                                false, 5)) {
        return false;
    }
    if (!CreateGraphicsPipeline("tonemap.vert.spv", "deferred.frag.spv", m_deferredPipelineLayout,
                                m_deferredLightRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr, 0,
                                false, false, false, false, false, false, &m_deferredLightPipeline)) {
        return false;
    }
    if (!CreateGraphicsPipeline("mesh.vert.spv", "mesh.frag.spv", m_meshPipelineLayout,
                                m_deferredOverlayRenderPass, VK_SAMPLE_COUNT_1_BIT, &binding,
                                attributes, 4, true, false, false, false, false, true,
                                &m_deferredTransparentPipeline)) {
        return false;
    }

    // OIT：透明累积（subpass 0，双颜色附件、深度测试不写入）与全屏合成（subpass 1）。
    if (!CreateGraphicsPipeline("mesh.vert.spv", "mesh_oit.frag.spv", m_meshPipelineLayout,
                                m_oitRenderPass, VK_SAMPLE_COUNT_1_BIT, &binding, attributes, 4,
                                true, false, false, false, false, false, &m_oitPipeline, false, 2,
                                VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, true, 0)) {
        return false;
    }
    if (!CreateGraphicsPipeline("tonemap.vert.spv", "oit_resolve.frag.spv", m_oitPipelineLayout,
                                m_oitRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr, 0, false,
                                false, false, false, false, true, &m_oitResolvePipeline, false, 1,
                                VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, 1)) {
        return false;
    }

    if (!CreateGraphicsPipeline("grid.vert.spv", "grid.frag.spv", m_skyPipelineLayout, m_sceneRenderPass,
                                m_sampleCount, nullptr, nullptr, 0, true, false, false, false, false,
                                true, &m_gridPipeline, false, 1,
                                VK_PRIMITIVE_TOPOLOGY_LINE_LIST)) {
        return false;
    }
    if (!CreateGraphicsPipeline("grid.vert.spv", "grid.frag.spv", m_skyPipelineLayout,
                                m_deferredOverlayRenderPass, VK_SAMPLE_COUNT_1_BIT, nullptr, nullptr,
                                0, true, false, false, false, false, true, &m_deferredGridPipeline,
                                false, 1, VK_PRIMITIVE_TOPOLOGY_LINE_LIST)) {
        return false;
    }

    if (!CreateDecalPipeline()) {
        return false;
    }

    VKE_LOG("渲染管线创建完成（PBR / 阴影 / 天空 / SSAO / SSR / Bloom / 色调映射 / FXAA / TAA / 自动曝光）");
    return true;
}

// 延迟贴花管线：程序化立方体 + 读场景深度投影，只混合反照率附件。
bool Renderer::CreateDecalPipeline() {
    const std::filesystem::path shaderDir = m_assetDir / "shaders";
    std::vector<char> vertexCode;
    std::vector<char> fragmentCode;
    if (!ReadFileBytes(shaderDir / "decal.vert.spv", vertexCode) ||
        !ReadFileBytes(shaderDir / "decal.frag.spv", fragmentCode)) {
        return false;
    }

    VkShaderModule vertexModule = VK_NULL_HANDLE;
    VkShaderModule fragmentModule = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    moduleInfo.codeSize = vertexCode.size();
    moduleInfo.pCode = reinterpret_cast<const uint32_t*>(vertexCode.data());
    VKE_VK_CHECK(vk::vkCreateShaderModule(m_context.Device(), &moduleInfo, nullptr, &vertexModule));
    moduleInfo.codeSize = fragmentCode.size();
    moduleInfo.pCode = reinterpret_cast<const uint32_t*>(fragmentCode.data());
    if (vk::vkCreateShaderModule(m_context.Device(), &moduleInfo, nullptr, &fragmentModule) !=
        VK_SUCCESS) {
        vk::vkDestroyShaderModule(m_context.Device(), vertexModule, nullptr);
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertexModule;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragmentModule;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vertexInput{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkViewport viewport{};
    viewport.width = static_cast<float>(m_swapchain.Extent().width);
    viewport.height = static_cast<float>(m_swapchain.Extent().height);
    viewport.maxDepth = 1.0f;
    VkRect2D scissor{};
    scissor.extent = m_swapchain.Extent();
    VkPipelineViewportStateCreateInfo viewportState{
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewportState.viewportCount = 1;
    viewportState.pViewports = &viewport;
    viewportState.scissorCount = 1;
    viewportState.pScissors = &scissor;

    VkPipelineRasterizationStateCreateInfo rasterization{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rasterization.polygonMode = VK_POLYGON_MODE_FILL;
    rasterization.cullMode = VK_CULL_MODE_BACK_BIT;
    rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterization.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    // 贴花只写反照率附件：其余附件写掩码为 0，避免覆盖 G-Buffer。
    VkPipelineColorBlendAttachmentState blendAttachments[5]{};
    blendAttachments[0].blendEnable = VK_TRUE;
    blendAttachments[0].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blendAttachments[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blendAttachments[0].colorBlendOp = VK_BLEND_OP_ADD;
    blendAttachments[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    blendAttachments[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blendAttachments[0].alphaBlendOp = VK_BLEND_OP_ADD;
    blendAttachments[0].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    for (uint32_t i = 1; i < 5; ++i) {
        blendAttachments[i].blendEnable = VK_FALSE;
        blendAttachments[i].colorWriteMask = 0;
    }
    VkPipelineColorBlendStateCreateInfo colorBlend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    colorBlend.attachmentCount = 5;
    colorBlend.pAttachments = blendAttachments;

    const VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{
        VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;

    VkGraphicsPipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterization;
    pipelineInfo.pMultisampleState = &multisample;
    pipelineInfo.pDepthStencilState = nullptr;
    pipelineInfo.pColorBlendState = &colorBlend;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = m_decalPipelineLayout;
    pipelineInfo.renderPass = m_decalRenderPass;
    pipelineInfo.subpass = 0;

    const VkResult result = vk::vkCreateGraphicsPipelines(m_context.Device(), m_pipelineCache, 1,
                                                          &pipelineInfo, nullptr, &m_decalPipeline);
    vk::vkDestroyShaderModule(m_context.Device(), vertexModule, nullptr);
    vk::vkDestroyShaderModule(m_context.Device(), fragmentModule, nullptr);
    if (result != VK_SUCCESS) {
        VKE_ERROR("创建贴花管线失败");
        return false;
    }
    return true;
}

bool Renderer::CreateSamplers() {
    VkSamplerCreateInfo textureInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    textureInfo.magFilter = VK_FILTER_LINEAR;
    textureInfo.minFilter = VK_FILTER_LINEAR;
    textureInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    textureInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    textureInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    textureInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    textureInfo.anisotropyEnable = m_samplerAnisotropy ? VK_TRUE : VK_FALSE;
    textureInfo.maxAnisotropy = std::min(8.0f, m_maxAnisotropy);
    textureInfo.maxLod = 16.0f;
    VKE_VK_CHECK(vk::vkCreateSampler(m_context.Device(), &textureInfo, nullptr, &m_textureSampler));

    VkSamplerCreateInfo hdrInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    hdrInfo.magFilter = VK_FILTER_LINEAR;
    hdrInfo.minFilter = VK_FILTER_LINEAR;
    hdrInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    hdrInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    hdrInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    hdrInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    hdrInfo.maxLod = 0.0f;
    VKE_VK_CHECK(vk::vkCreateSampler(m_context.Device(), &hdrInfo, nullptr, &m_hdrSampler));

    VkSamplerCreateInfo cubeInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    cubeInfo.magFilter = VK_FILTER_LINEAR;
    cubeInfo.minFilter = VK_FILTER_LINEAR;
    cubeInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    cubeInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    cubeInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    cubeInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    cubeInfo.maxLod = 16.0f;
    VKE_VK_CHECK(vk::vkCreateSampler(m_context.Device(), &cubeInfo, nullptr, &m_cubeSampler));

    VkSamplerCreateInfo lutInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    lutInfo.magFilter = VK_FILTER_LINEAR;
    lutInfo.minFilter = VK_FILTER_LINEAR;
    lutInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    lutInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    lutInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    lutInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    lutInfo.maxLod = 0.0f;
    VKE_VK_CHECK(vk::vkCreateSampler(m_context.Device(), &lutInfo, nullptr, &m_lutSampler));

    VkSamplerCreateInfo postInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    postInfo.magFilter = VK_FILTER_LINEAR;
    postInfo.minFilter = VK_FILTER_LINEAR;
    postInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    postInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    postInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    postInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    postInfo.maxLod = 0.0f;
    VKE_VK_CHECK(vk::vkCreateSampler(m_context.Device(), &postInfo, nullptr, &m_postSampler));

    VkSamplerCreateInfo depthInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    depthInfo.magFilter = VK_FILTER_NEAREST;
    depthInfo.minFilter = VK_FILTER_NEAREST;
    depthInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    depthInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    depthInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    depthInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    depthInfo.maxLod = 0.0f;
    VKE_VK_CHECK(vk::vkCreateSampler(m_context.Device(), &depthInfo, nullptr, &m_depthSampler));
    return true;
}

void Renderer::DestroyDescriptors() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    if (m_scenePool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_scenePool, nullptr);
        m_scenePool = VK_NULL_HANDLE;
    }
    if (m_shadowInstancePool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_shadowInstancePool, nullptr);
        m_shadowInstancePool = VK_NULL_HANDLE;
    }
    m_shadowInstanceSets.clear();
    if (m_tonemapPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_tonemapPool, nullptr);
        m_tonemapPool = VK_NULL_HANDLE;
    }
    if (m_postPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_postPool, nullptr);
        m_postPool = VK_NULL_HANDLE;
    }
    if (m_ssaoPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_ssaoPool, nullptr);
        m_ssaoPool = VK_NULL_HANDLE;
    }
    if (m_ssrPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_ssrPool, nullptr);
        m_ssrPool = VK_NULL_HANDLE;
    }
    if (m_ssgiPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_ssgiPool, nullptr);
        m_ssgiPool = VK_NULL_HANDLE;
    }
    if (m_reflectionPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_reflectionPool, nullptr);
        m_reflectionPool = VK_NULL_HANDLE;
    }
    m_reflectionSceneSets.clear();
    if (m_aaPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_aaPool, nullptr);
        m_aaPool = VK_NULL_HANDLE;
    }
    if (m_gbufferPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_gbufferPool, nullptr);
        m_gbufferPool = VK_NULL_HANDLE;
    }
    if (m_oitPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_oitPool, nullptr);
        m_oitPool = VK_NULL_HANDLE;
    }
    m_oitInputSets.clear();
    m_aaSets.clear();
    m_gbufferSets.clear();
    m_shadowInstanceSets.clear();
    m_sceneSets.clear();
    m_tonemapSets.clear();
    m_brightInputSets.clear();
    m_bloomDown1InputSets.clear();
    m_bloomDown2InputSets.clear();
    m_bloomUp1InputSets.clear();
    m_ssaoSets.clear();
    m_ssrSets.clear();

    if (m_sceneSetLayout != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorSetLayout(device, m_sceneSetLayout, nullptr);
        m_sceneSetLayout = VK_NULL_HANDLE;
    }
    if (m_materialSetLayout != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorSetLayout(device, m_materialSetLayout, nullptr);
        m_materialSetLayout = VK_NULL_HANDLE;
    }
    if (m_tonemapSetLayout != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorSetLayout(device, m_tonemapSetLayout, nullptr);
        m_tonemapSetLayout = VK_NULL_HANDLE;
    }
    if (m_postSetLayout != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorSetLayout(device, m_postSetLayout, nullptr);
        m_postSetLayout = VK_NULL_HANDLE;
    }
    if (m_ssaoSetLayout != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorSetLayout(device, m_ssaoSetLayout, nullptr);
        m_ssaoSetLayout = VK_NULL_HANDLE;
    }
    if (m_ssrSetLayout != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorSetLayout(device, m_ssrSetLayout, nullptr);
        m_ssrSetLayout = VK_NULL_HANDLE;
    }
    if (m_ssgiSetLayout != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorSetLayout(device, m_ssgiSetLayout, nullptr);
        m_ssgiSetLayout = VK_NULL_HANDLE;
    }
    if (m_shadowInstanceSetLayout != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorSetLayout(device, m_shadowInstanceSetLayout, nullptr);
        m_shadowInstanceSetLayout = VK_NULL_HANDLE;
    }
    if (m_gbufferSetLayout != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorSetLayout(device, m_gbufferSetLayout, nullptr);
        m_gbufferSetLayout = VK_NULL_HANDLE;
    }
    if (m_decalSetLayout != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorSetLayout(device, m_decalSetLayout, nullptr);
        m_decalSetLayout = VK_NULL_HANDLE;
    }
    if (m_oitSetLayout != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorSetLayout(device, m_oitSetLayout, nullptr);
        m_oitSetLayout = VK_NULL_HANDLE;
    }

    if (m_textureSampler != VK_NULL_HANDLE) {
        vk::vkDestroySampler(device, m_textureSampler, nullptr);
        m_textureSampler = VK_NULL_HANDLE;
    }
    if (m_hdrSampler != VK_NULL_HANDLE) {
        vk::vkDestroySampler(device, m_hdrSampler, nullptr);
        m_hdrSampler = VK_NULL_HANDLE;
    }
    if (m_cubeSampler != VK_NULL_HANDLE) {
        vk::vkDestroySampler(device, m_cubeSampler, nullptr);
        m_cubeSampler = VK_NULL_HANDLE;
    }
    if (m_lutSampler != VK_NULL_HANDLE) {
        vk::vkDestroySampler(device, m_lutSampler, nullptr);
        m_lutSampler = VK_NULL_HANDLE;
    }
    if (m_postSampler != VK_NULL_HANDLE) {
        vk::vkDestroySampler(device, m_postSampler, nullptr);
        m_postSampler = VK_NULL_HANDLE;
    }
    if (m_depthSampler != VK_NULL_HANDLE) {
        vk::vkDestroySampler(device, m_depthSampler, nullptr);
        m_depthSampler = VK_NULL_HANDLE;
    }
}

void Renderer::DestroyPipelines(bool destroyLayouts) {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    VkPipeline* pipelines[] = {&m_meshPipeline,     &m_meshDoubleSidedPipeline, &m_transparentPipeline,
                               &m_wireframePipeline, &m_skyPipeline,            &m_shadowPipeline,
                               &m_tonemapPipeline,   &m_brightPipeline,         &m_bloomDownPipeline,
                               &m_bloomUpPipeline,
                               &m_ssaoPipeline,      &m_ssaoBlurPipeline,       &m_ssrPipeline,
                               &m_ssgiPipeline,
                               &m_fxaaPipeline,
                               &m_taaPipeline,
                               &m_luminancePipeline,
                               &m_gbufferPipeline,
                               &m_gbufferDoubleSidedPipeline,
                               &m_deferredLightPipeline,
                               &m_deferredTransparentPipeline,
                               &m_gridPipeline,
                               &m_deferredGridPipeline,
                               &m_decalPipeline,
                               &m_occlusionPipeline,
                               &m_reflectionPipeline,
                               &m_reflectionSkyPipeline,
                               &m_oitPipeline,
                               &m_oitResolvePipeline};
    for (VkPipeline* pipeline : pipelines) {
        if (*pipeline != VK_NULL_HANDLE) {
            vk::vkDestroyPipeline(device, *pipeline, nullptr);
            *pipeline = VK_NULL_HANDLE;
        }
    }

    if (!destroyLayouts) {
        return;
    }
    VkPipelineLayout* layouts[] = {&m_meshPipelineLayout, &m_skyPipelineLayout, &m_shadowPipelineLayout,
                                   &m_tonemapPipelineLayout, &m_bloomPipelineLayout,
                                   &m_ssaoPipelineLayout, &m_ssrPipelineLayout, &m_ssgiPipelineLayout,
                                   &m_aaPipelineLayout,
                                   &m_decalPipelineLayout,
                                   &m_deferredPipelineLayout,
                                   &m_oitPipelineLayout};
    for (VkPipelineLayout* layout : layouts) {
        if (*layout != VK_NULL_HANDLE) {
            vk::vkDestroyPipelineLayout(device, *layout, nullptr);
            *layout = VK_NULL_HANDLE;
        }
    }
}

// GPU 聚簇：单独创建 compute 管线（不带渲染通道 / 顶点输入）。
bool Renderer::CreateClusterPipeline() {
    const std::filesystem::path shaderDir = m_assetDir / "shaders";

    std::vector<char> code;
    if (!ReadFileBytes(shaderDir / "cluster.comp.spv", code)) {
        VKE_ERROR("缺少 cluster.comp.spv，聚簇将回退到 CPU 分配");
        return false;
    }
    if (code.size() % 4 != 0) {
        VKE_ERROR("cluster.comp.spv 大小无效");
        return false;
    }

    VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    moduleInfo.codeSize = code.size();
    moduleInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
    VkShaderModule module = VK_NULL_HANDLE;
    if (vk::vkCreateShaderModule(m_context.Device(), &moduleInfo, nullptr, &module) != VK_SUCCESS) {
        return false;
    }

    VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = module;
    stage.pName = "main";

    VkComputePipelineCreateInfo createInfo{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    createInfo.stage = stage;
    createInfo.layout = m_clusterPipelineLayout;

    const VkResult result = vk::vkCreateComputePipelines(m_context.Device(), m_pipelineCache, 1,
                                                         &createInfo, nullptr, &m_clusterPipeline);
    vk::vkDestroyShaderModule(m_context.Device(), module, nullptr);
    if (result != VK_SUCCESS) {
        VKE_ERROR("创建聚簇 compute 管线失败: %d", static_cast<int>(result));
        m_clusterPipeline = VK_NULL_HANDLE;
        return false;
    }
    VKE_LOG("GPU 聚簇 compute 管线已创建");
    return true;
}

bool Renderer::CreateGpuCullPipeline() {
    const std::filesystem::path shaderDir = m_assetDir / "shaders";

    std::vector<char> code;
    if (!ReadFileBytes(shaderDir / "cull.comp.spv", code)) {
        VKE_ERROR("缺少 cull.comp.spv，GPU-driven 渲染将回退到 CPU 剔除");
        return false;
    }
    if (code.size() % 4 != 0) {
        VKE_ERROR("cull.comp.spv 大小无效");
        return false;
    }

    VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    moduleInfo.codeSize = code.size();
    moduleInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
    VkShaderModule module = VK_NULL_HANDLE;
    if (vk::vkCreateShaderModule(m_context.Device(), &moduleInfo, nullptr, &module) != VK_SUCCESS) {
        return false;
    }

    VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = module;
    stage.pName = "main";

    VkComputePipelineCreateInfo createInfo{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    createInfo.stage = stage;
    createInfo.layout = m_cullPipelineLayout;

    const VkResult result = vk::vkCreateComputePipelines(m_context.Device(), m_pipelineCache, 1,
                                                         &createInfo, nullptr, &m_cullPipeline);
    vk::vkDestroyShaderModule(m_context.Device(), module, nullptr);
    if (result != VK_SUCCESS) {
        VKE_ERROR("创建 GPU 剔除 compute 管线失败: %d", static_cast<int>(result));
        m_cullPipeline = VK_NULL_HANDLE;
        return false;
    }
    VKE_LOG("GPU-driven 剔除 compute 管线已创建");
    return true;
}

} // namespace vke
