#define GLM_ENABLE_EXPERIMENTAL

#include "editor/EditorUI.h"
#include "editor/EditorUIInternal.h"

#include "core/Camera.h"
#include "renderer/loader/ModelLoader.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtx/euler_angles.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>

namespace vke {
using namespace editor_detail;

void EditorUI::DrawRenderSettings(Renderer& renderer) {
    // 独立的全局渲染配置窗口：可从 View 菜单开关，也可拖出停靠。
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(460.0f, viewport->WorkSize.y * 0.8f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(420.0f, 320.0f), ImVec2(8192.0f, 8192.0f));
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - 480.0f,
                                   viewport->WorkPos.y + 40.0f),
                            ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Render Settings", &m_showRenderSettings)) {
        ImGui::End();
        return;
    }

    Renderer::DebugSettings& settings = renderer.Settings();

    // 质量预设：一键覆盖相关开关，便于在性能与画质之间快速切换。
    auto applyQualityPreset = [&settings](int level) {
        switch (level) {
        case 0: // 低
            settings.deferred = false;
            settings.msaa = true;
            settings.aaMode = 0;
            settings.ssao = false;
            settings.bloom = false;
            settings.ssr = false;
            settings.ssgi = false;
            settings.dof = false;
            settings.lightShadows = false;
            settings.shadowDistance = 35.0f;
            settings.lod = true;
            settings.occlusionCulling = true;
            break;
        case 1: // 中
            settings.deferred = false;
            settings.msaa = true;
            settings.aaMode = 0;
            settings.ssao = true;
            settings.ssaoStrength = 0.8f;
            settings.bloom = true;
            settings.ssr = false;
            settings.ssgi = false;
            settings.dof = false;
            settings.lightShadows = true;
            settings.shadowDistance = 50.0f;
            break;
        case 2: // 高
            settings.deferred = true;
            settings.msaa = false;
            settings.aaMode = 1; // FXAA
            settings.ssao = true;
            settings.bloom = true;
            settings.ssr = true;
            settings.ssgi = false;
            settings.dof = false;
            settings.lightShadows = true;
            settings.shadowDistance = 60.0f;
            break;
        default: // 电影
            settings.deferred = true;
            settings.msaa = false;
            settings.aaMode = 2; // TAA
            settings.ssao = true;
            settings.bloom = true;
            settings.ssr = true;
            settings.ssgi = true;
            settings.dof = true;
            settings.lightShadows = true;
            settings.shadowDistance = 80.0f;
            break;
        }
    };
    ImGui::TextDisabled("质量预设");
    if (ImGui::Button("低")) applyQualityPreset(0);
    ImGui::SameLine();
    if (ImGui::Button("中")) applyQualityPreset(1);
    ImGui::SameLine();
    if (ImGui::Button("高")) applyQualityPreset(2);
    ImGui::SameLine();
    if (ImGui::Button("电影")) applyQualityPreset(3);
    ImGui::SameLine();
    ImGui::TextDisabled("（会覆盖相关开关）");

    if (SectionHeader("画面与曝光", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::DragFloat("Exposure", &settings.exposure, 0.01f, 0.2f, 3.0f);
        ImGui::Checkbox("Auto Exposure", &settings.autoExposure);
        if (settings.autoExposure) {
            ImGui::DragFloat("Exposure Compensation (EV)", &settings.exposureCompensation, 0.01f,
                             -4.0f, 4.0f);
            ImGui::DragFloat("Adaptation Speed", &settings.adaptationSpeed, 0.05f, 0.1f, 10.0f);
        }
        ImGui::DragFloat("IBL Intensity", &settings.iblIntensity, 0.005f, 0.0f, 2.0f);
        ImGui::Checkbox("Ground Grid", &settings.grid);

        ImGui::SeparatorText("Environment Map");
        static char envPath[512] = "";
        static bool envPathInitialized = false;
        if (!envPathInitialized) {
            std::snprintf(envPath, sizeof(envPath), "%s", settings.environmentPath.c_str());
            envPathInitialized = true;
        }
        ImGui::InputText("HDR File", envPath, sizeof(envPath));
        if (ImGui::Button("Load HDR Environment")) {
            renderer.LoadEnvironmentMap(std::filesystem::path(envPath));
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", settings.environmentLoaded ? "已加载" : "程序化天空");
        if (!renderer.TextureCompressionSupported()) {
            ImGui::BeginDisabled();
        }
        ImGui::Checkbox("BC Texture Compression", &settings.textureCompression);
        if (!renderer.TextureCompressionSupported()) {
            ImGui::EndDisabled();
        }
        ImGui::TextDisabled("纹理压缩仅对之后加载的模型生效");
    }

    if (SectionHeader("光照与阴影", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Checkbox("Shadows", &settings.shadows);
        ImGui::Checkbox("Spot/Point Shadows", &settings.lightShadows);
        ImGui::DragFloat("Shadow Distance", &settings.shadowDistance, 0.5f, 10.0f, 150.0f);
        ImGui::Checkbox("LOD", &settings.lod);
        if (settings.lod) {
            ImGui::DragFloat("LOD Bias", &settings.lodBias, 0.01f, 0.1f, 4.0f);
        }
    }

    if (SectionHeader("性能与剔除", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Checkbox("Frustum Culling", &settings.frustumCulling);
        ImGui::BeginDisabled(!renderer.GpuDrivenReady());
        ImGui::Checkbox("GPU-Driven Rendering", &settings.gpuDriven);
        ImGui::EndDisabled();
        if (!renderer.GpuDrivenReady()) {
            ImGui::TextDisabled("cull.comp.spv 缺失，已回退 CPU 剔除");
        }
        ImGui::Checkbox("Virtual Textures (Albedo)", &settings.virtualTextures);
        if (renderer.VirtualTextureActive() && settings.virtualTextures) {
            ImGui::TextDisabled("Virtual Texture: %u/%u 页常驻（材质 %u）",
                                renderer.VirtualTextureResidentPages(),
                                renderer.VirtualTexturePageCount(),
                                renderer.VirtualTextureMaterial());
        } else {
            ImGui::TextDisabled("Virtual Texture: 未启用或未找到合适 albedo");
        }
        ImGui::Checkbox("Occlusion Culling", &settings.occlusionCulling);
        ImGui::TextDisabled("Visible: %u  Occluded: %u", renderer.VisibleInstanceCount(),
                            renderer.OccludedInstanceCount());
        ImGui::SeparatorText("Clustered Lighting");
        ImGui::Checkbox("GPU Cluster Assignment", &settings.gpuClusterAssignment);
        ImGui::BeginDisabled(!settings.gpuClusterAssignment || !renderer.Capabilities().compute);
        ImGui::Checkbox("Async Compute Queue", &settings.asyncCompute);
        ImGui::EndDisabled();
        if (settings.gpuClusterAssignment) {
            ImGui::TextDisabled("本帧: %s", renderer.AsyncComputeActive()
                                                ? "compute 队列并行"
                                                : (renderer.GpuClusterActive() ? "图形队列内派发"
                                                                               : "未生效"));
        }
        ImGui::Checkbox("Wireframe", &settings.wireframe);
        ImGui::SeparatorText("Render Path");
        ImGui::Checkbox("Deferred Rendering", &settings.deferred);
        if (settings.deferred) {
            ImGui::TextDisabled("不透明走 G-Buffer，透明前向叠加；延迟模式强制关闭 MSAA");
        }
        ImGui::Checkbox("Order-Independent Transparency", &settings.oit);
        if (settings.oit && !settings.deferred && settings.msaa) {
            ImGui::TextDisabled("MSAA 开启时回退距离排序混合；关闭 MSAA 后启用 WBOIT");
        }
        if (settings.deferred) {
            ImGui::BeginDisabled();
        }
        ImGui::Checkbox("MSAA 4x", &settings.msaa);
        if (settings.deferred) {
            ImGui::EndDisabled();
        }
        const char* aaModes[] = {"Off", "FXAA", "TAA"};
        ImGui::Combo("Anti-Aliasing", &settings.aaMode, aaModes, 3);
    }

    if (SectionHeader("后处理", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Checkbox("Bloom", &settings.bloom);
        if (settings.bloom) {
            ImGui::DragFloat("Bloom Intensity", &settings.bloomIntensity, 0.01f, 0.0f, 2.0f);
            ImGui::DragFloat("Bloom Threshold", &settings.bloomThreshold, 0.01f, 0.0f, 4.0f);
        }
        ImGui::Checkbox("SSAO", &settings.ssao);
        if (settings.ssao) {
            ImGui::DragFloat("SSAO Strength", &settings.ssaoStrength, 0.01f, 0.0f, 1.0f);
            ImGui::DragFloat("SSAO Radius", &settings.ssaoRadius, 0.01f, 0.1f, 2.0f);
        }
        const char* tonemapModes[] = {"Reinhard", "ACES", "AgX"};
        ImGui::Combo("Tone Mapping", &settings.tonemapMode, tonemapModes, 3);

        // 以下效果需要采样深度；延迟模式使用 1x 深度，因此同样可用。
        const bool depthSampling = !settings.msaa || settings.deferred;
        if (!depthSampling) {
            ImGui::TextDisabled("景深 / 运动模糊 / SSR 需要关闭 MSAA");
        }
        if (ImGui::Checkbox("Depth of Field", &settings.dof) && !depthSampling) {
            settings.dof = false;
        }
        if (settings.dof) {
            ImGui::DragFloat("Focus Distance", &settings.dofFocusDistance, 0.05f, 0.1f, 100.0f);
            ImGui::DragFloat("Focus Range", &settings.dofRange, 0.05f, 0.1f, 50.0f);
            ImGui::DragFloat("Aperture", &settings.dofAperture, 0.01f, 0.0f, 3.0f);
        }
        if (ImGui::Checkbox("Motion Blur", &settings.motionBlur) && !depthSampling) {
            settings.motionBlur = false;
        }
        if (settings.motionBlur) {
            ImGui::DragFloat("Shutter", &settings.motionShutter, 0.01f, 0.0f, 2.0f);
        }
        if (ImGui::Checkbox("SSR", &settings.ssr) && !depthSampling) {
            settings.ssr = false;
        }
        if (settings.ssr) {
            ImGui::DragFloat("SSR Intensity", &settings.ssrIntensity, 0.01f, 0.0f, 3.0f);
        }
        if (ImGui::Checkbox("SSGI", &settings.ssgi) && !depthSampling) {
            settings.ssgi = false;
        }
        if (settings.ssgi) {
            ImGui::DragFloat("SSGI Intensity", &settings.ssgiIntensity, 0.01f, 0.0f, 3.0f);
            ImGui::DragFloat("SSGI Radius", &settings.ssgiRadius, 0.1f, 0.5f, 30.0f);
            ImGui::TextDisabled("一次弹射的屏幕空间间接光；延迟模式下使用 G-Buffer 反照率");
        }

        ImGui::SeparatorText("Planar Reflection");
        ImGui::Checkbox("Planar Reflection", &settings.planarReflection);
        if (settings.planarReflection) {
            ImGui::DragFloat("Reflection Intensity", &settings.planarReflectionIntensity, 0.01f,
                             0.0f, 2.0f);
            ImGui::DragFloat("Mirror Plane Y", &settings.planarReflectionPlaneY, 0.01f, -20.0f,
                             20.0f);
            ImGui::TextDisabled("需给材质勾选 Planar Reflection；粗糙度越低倒影越清晰");
        }

        ImGui::SeparatorText("Non-Photorealistic");
        ImGui::SliderInt("Toon Bands", &settings.toonBands, 1, 8);
        ImGui::TextDisabled("描边随 Toon 材质自动启用，粗细与颜色在材质的 Inspector 中设置");

        ImGui::SeparatorText("Color Grading");
        ImGui::DragFloat("Contrast", &settings.colorContrast, 0.01f, 0.0f, 2.0f);
        ImGui::DragFloat("Saturation", &settings.colorSaturation, 0.01f, 0.0f, 2.0f);
        ImGui::DragFloat("Temperature", &settings.colorTemperature, 0.01f, -1.0f, 1.0f);
        ImGui::DragFloat("Vignette", &settings.vignette, 0.01f, 0.0f, 1.0f);
        if (ImGui::Button("Reset Grading")) {
            settings.colorContrast = 1.0f;
            settings.colorSaturation = 1.0f;
            settings.colorTemperature = 0.0f;
            settings.vignette = 0.0f;
        }
    }

    // 光线追踪预览属于渲染配置，从原 Experimental 移入此处。
    if (SectionHeader("光线追踪")) {
        if (renderer.RayTracingPipelineReady()) {
            ImGui::Checkbox("Ray Tracing Preview", &settings.rayTracing);
            static const char* rtModeNames[] = {"Beauty", "Path Tracing", "Volume", "Whitted"};
            int rtMode = std::clamp(settings.rayTracingMode, 0, 3);
            if (ImGui::Combo("RT Mode", &rtMode, rtModeNames, 4)) {
                settings.rayTracingMode = rtMode;
            }
            const char* modeHints[] = {"单次追踪 + 直接光照",
                                       "余弦漫反射弹射 + 渐进累积",
                                       "程序化云/雾体积积分",
                                       "镜面反射 + 玻璃折射 + 硬阴影"};
            ImGui::TextDisabled("%s", modeHints[rtMode]);
            if (rtMode == 1) {
                ImGui::Text("Path Tracing 样本: %u", renderer.PathTraceSampleCount());
            }
            ImGui::TextDisabled("相机移动会重置累积；--rt-mode N 可直接启动对应模式");
        } else {
            ImGui::TextDisabled("光追预览管线不可用");
        }
    }

    ImGui::End();
}


} // namespace vke
