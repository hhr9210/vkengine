#include "renderer/Renderer.h"

#include "core/Log.h"
#include "renderer/gpu/GpuImageUtils.h"

#include <imgui.h>
#include <imgui_impl_vulkan.h>
#include <imgui_impl_win32.h>

#include <stb_image.h>

#include <cstring>

namespace vke {
namespace {

// 将引擎动态加载的 Vulkan 入口提供给 ImGui 后端。
PFN_vkVoidFunction ImGuiVulkanLoader(const char* name, void* /*userData*/) {
#define VKE_MATCH_FN(fn) \
    if (std::strcmp(name, #fn) == 0) return reinterpret_cast<PFN_vkVoidFunction>(::vke::vk::fn);
    VKE_VK_INSTANCE_FUNCTIONS(VKE_MATCH_FN)
    VKE_VK_DEVICE_FUNCTIONS(VKE_MATCH_FN)
#undef VKE_MATCH_FN
    return nullptr;
}

} // namespace

bool Renderer::CreateUiFramebuffers() {
    const auto& views = m_swapchain.ImageViews();
    const VkExtent2D extent = m_swapchain.Extent();
    m_uiFramebuffers.assign(views.size(), VK_NULL_HANDLE);
    for (size_t i = 0; i < views.size(); ++i) {
        VkFramebufferCreateInfo createInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        createInfo.renderPass = m_uiRenderPass;
        createInfo.attachmentCount = 1;
        createInfo.pAttachments = &views[i];
        createInfo.width = extent.width;
        createInfo.height = extent.height;
        createInfo.layers = 1;
        VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &createInfo, nullptr,
                                             &m_uiFramebuffers[i]));
    }
    return true;
}

VkDescriptorSet Renderer::LoadAssetPreview(const std::filesystem::path& path, uint32_t& outWidth,
                                           uint32_t& outHeight) {
    const std::string key = path.string();
    auto existing = m_assetPreviews.find(key);
    if (existing != m_assetPreviews.end()) {
        outWidth = existing->second.width;
        outHeight = existing->second.height;
        return existing->second.imguiId;
    }

    // 缺省返回空描述符，调用方按“无缩略图”处理。

    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* pixels = stbi_load(key.c_str(), &width, &height, &channels, 4);
    if (pixels == nullptr || width <= 0 || height <= 0) {
        if (pixels != nullptr) {
            stbi_image_free(pixels);
        }
        return VK_NULL_HANDLE;
    }

    TextureData data;
    data.width = static_cast<uint32_t>(width);
    data.height = static_cast<uint32_t>(height);
    data.rgba.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
    stbi_image_free(pixels);

    EditorTexture entry;
    if (!CreateTexture(data, true, entry.texture)) {
        return VK_NULL_HANDLE;
    }
    entry.width = data.width;
    entry.height = data.height;
    if (m_imguiInitialized) {
        entry.imguiId = ImGui_ImplVulkan_AddTexture(m_textureSampler, entry.texture.view,
                                                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    outWidth = entry.width;
    outHeight = entry.height;
    m_assetPreviews[key] = std::move(entry);
    return m_assetPreviews[key].imguiId;
}

bool Renderer::CreateRtTextureIds() {
    DestroyRtTextureIds();
    if (!m_imguiInitialized || !m_rayTracingPass.Enabled() || !m_rayTracingPass.HasOutputs()) {
        return false;
    }
    m_rtTextureIds.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        const VkImageView view = m_rayTracingPass.OutputView(i);
        if (view == VK_NULL_HANDLE) {
            DestroyRtTextureIds();
            return false;
        }
        m_rtTextureIds[i] = ImGui_ImplVulkan_AddTexture(
            m_postSampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    return true;
}

void Renderer::DestroyRtTextureIds() {
    if (!m_imguiInitialized) {
        m_rtTextureIds.clear();
        return;
    }
    for (VkDescriptorSet id : m_rtTextureIds) {
        if (id != VK_NULL_HANDLE) {
            ImGui_ImplVulkan_RemoveTexture(id);
        }
    }
    m_rtTextureIds.clear();
}

bool Renderer::InitImGui() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = "vkengine-editor.ini";
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.FontGlobalScale = 1.15f;
    ImGui::StyleColorsDark();

    if (!ImGui_ImplWin32_Init(m_hwnd)) {
        return false;
    }

    if (!ImGui_ImplVulkan_LoadFunctions(ImGuiVulkanLoader, nullptr)) {
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        return false;
    }

    ImGui_ImplVulkan_InitInfo info{};
    info.Instance = m_context.Instance();
    info.PhysicalDevice = m_context.PhysicalDevice();
    info.Device = m_context.Device();
    info.QueueFamily = m_context.GraphicsFamily();
    info.Queue = m_context.GraphicsQueue();
    info.DescriptorPool = VK_NULL_HANDLE;
    info.DescriptorPoolSize = 512;
    info.RenderPass = m_uiRenderPass;
    info.Subpass = 0;
    info.MinImageCount = 2;
    info.ImageCount = m_swapchain.ImageCount();
    info.MSAASamples = VK_SAMPLE_COUNT_1_BIT;

    if (!ImGui_ImplVulkan_Init(&info)) {
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        return false;
    }
    m_imguiInitialized = true;
    return true;
}




void Renderer::DestroyUiFramebuffers() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    for (VkFramebuffer framebuffer : m_uiFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    m_uiFramebuffers.clear();
}

void Renderer::DestroyAssetPreviews() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        m_assetPreviews.clear();
        return;
    }
    if (m_imguiInitialized) {
        for (auto& entry : m_assetPreviews) {
            if (entry.second.imguiId != VK_NULL_HANDLE) {
                ImGui_ImplVulkan_RemoveTexture(entry.second.imguiId);
            }
        }
    }
    for (auto& entry : m_assetPreviews) {
        gpu::DestroyGpuTexture(device, entry.second.texture);
    }
    m_assetPreviews.clear();
}







void Renderer::ShutdownImGui() {
    if (!m_imguiInitialized) {
        return;
    }
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    m_imguiInitialized = false;
}

void Renderer::BeginUIFrame() {
    if (!m_imguiInitialized) {
        return;
    }
    // 视口尺寸变化先重建离屏资源，保证本帧 UI 使用新的纹理句柄。
    if (m_viewportDirty) {
        RecreateViewportResources();
    }
    ImGui_ImplWin32_NewFrame();
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
}

} // namespace vke
