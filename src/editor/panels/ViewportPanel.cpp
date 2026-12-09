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

void EditorUI::DrawViewport(Renderer& renderer, Camera& camera, float fps) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    if (!ImGui::Begin("Viewport", &m_showViewport, flags)) {
        ImGui::PopStyleVar();
        ImGui::End();
        return;
    }

    ImVec2 avail = ImGui::GetContentRegionAvail();
    const int width = std::max(16, static_cast<int>(avail.x));
    const int height = std::max(16, static_cast<int>(avail.y));
    const int renderWidth = std::max(16, static_cast<int>(static_cast<float>(width) * m_viewportScale));
    const int renderHeight = std::max(16, static_cast<int>(static_cast<float>(height) * m_viewportScale));
    renderer.SetViewportExtent(static_cast<uint32_t>(renderWidth), static_cast<uint32_t>(renderHeight));
    camera.SetAspect(static_cast<float>(width) / static_cast<float>(height));
    m_viewportAspect = static_cast<float>(width) / static_cast<float>(height);
    m_lastEditorCameraPosition = camera.Position();
    m_lastEditorCameraYaw = camera.YawDegrees();
    m_lastEditorCameraPitch = camera.PitchDegrees();

    // 选中的场景摄像机可能已被删除或改类型，失效时回退编辑相机。
    if (m_viewCameraObject >= 0) {
        const Renderer::SceneObjectDesc* selectedCamera =
            renderer.SceneObjectAt(static_cast<size_t>(m_viewCameraObject));
        if (selectedCamera == nullptr || !selectedCamera->IsCamera()) {
            m_viewCameraObject = -1;
        }
    }
    // 叠加层（拾取 / Gizmo / 灯光图标）跟随当前视口相机。
    Camera sceneViewCamera;
    if (m_viewCameraObject >= 0) {
        sceneViewCamera = renderer.BuildCameraForObject(m_viewCameraObject, m_viewportAspect);
    }
    const Camera& viewCamera = m_viewCameraObject >= 0 ? sceneViewCamera : camera;

    const VkDescriptorSet texture = renderer.ViewportTextureId();
    if (texture != VK_NULL_HANDLE) {
        ImGui::Image(reinterpret_cast<ImTextureID>(texture), avail, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f));
        // 从 Assets 拖入模型到视口：追加到当前场景。
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("VKE_ASSET_PATH")) {
                const std::string path(static_cast<const char*>(payload->Data));
                if (IsModelExtension(ToLower(std::filesystem::path(path).extension().string()))) {
                    std::vector<Renderer::SceneObjectDesc> before = renderer.SnapshotSceneObjects();
                    if (renderer.AppendModelFromFile(path)) {
                        PushSceneUndo(renderer, std::move(before));
                        const int last = static_cast<int>(renderer.SceneObjectCount()) - 1;
                        if (last >= 0) {
                            SelectOnly(last);
                        }
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }
    } else {
        ImGui::Dummy(avail);
        ImGui::SetCursorPos(ImVec2(16.0f, 16.0f));
        ImGui::TextUnformatted("Viewport texture unavailable");
    }

    m_viewportHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    m_viewportFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

    const ImVec2 origin = ImGui::GetItemRectMin();
    ImDrawList* drawList = ImGui::GetWindowDrawList();

    // 左键点击（无 Alt）在视口内做射线拾取，选中最近的可见对象。
    if (m_viewportHovered && texture != VK_NULL_HANDLE && !ImGuizmo::IsOver() &&
        !ImGui::GetIO().KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        avail.x > 0.0f && avail.y > 0.0f) {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const float u = (mouse.x - origin.x) / avail.x;
        const float v = (mouse.y - origin.y) / avail.y;
        if (u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f) {
            const glm::mat4 inverseViewProjection = glm::inverse(viewCamera.ViewProjection());
            glm::vec4 nearPoint =
                inverseViewProjection * glm::vec4(u * 2.0f - 1.0f, v * 2.0f - 1.0f, 0.0f, 1.0f);
            glm::vec4 farPoint =
                inverseViewProjection * glm::vec4(u * 2.0f - 1.0f, v * 2.0f - 1.0f, 1.0f, 1.0f);
            nearPoint /= nearPoint.w;
            farPoint /= farPoint.w;
            const glm::vec3 rayOrigin = viewCamera.Position();
            const glm::vec3 rayDir = glm::normalize(glm::vec3(farPoint) - glm::vec3(nearPoint));

            int best = kNoSelection;
            float bestT = 1.0e30f;
            const size_t count = renderer.SceneObjectCount();
            for (size_t i = 0; i < count; ++i) {
                Renderer::SceneObjectDesc* object = renderer.SceneObjectAt(i);
                if (object == nullptr || !object->visible) {
                    continue;
                }
                const glm::mat4 model = renderer.WorldTransform(i);
                const glm::vec3 center = glm::vec3(
                    model * glm::vec4(renderer.MeshBoundsCenter(object->meshIndex), 1.0f));
                const float maxScale =
                    std::max({glm::length(glm::vec3(model[0])), glm::length(glm::vec3(model[1])),
                              glm::length(glm::vec3(model[2]))});
                const float radius = renderer.MeshBoundsRadius(object->meshIndex) *
                                     std::max(maxScale, 1.0e-4f);
                if (radius <= 0.0f) {
                    continue;
                }
                const glm::vec3 oc = center - rayOrigin;
                const float tca = glm::dot(oc, rayDir);
                if (tca < 0.0f) {
                    continue;
                }
                const float d2 = glm::dot(oc, oc) - tca * tca;
                const float r2 = radius * radius;
                if (d2 > r2) {
                    continue;
                }
                const float t = tca - std::sqrt(r2 - d2);
                if (t >= 0.0f && t < bestT) {
                    bestT = t;
                    best = static_cast<int>(i);
                }
            }
            const ImGuiIO& io = ImGui::GetIO();
            if (best != kNoSelection) {
                if (io.KeyCtrl) {
                    ToggleSelected(best);
                } else if (io.KeyShift) {
                    SelectRange(best, renderer.SceneObjectCount());
                } else {
                    SelectOnly(best);
                }
            } else if (!io.KeyCtrl && !io.KeyShift) {
                // 点空白处没有命中任何物体：取消选择，同时隐藏选中对象的 Gizmo 高亮。
                ClearSelection();
            }
        }
    }

    // F 聚焦选中对象：保持朝向，把相机移到能完整看到包围球的距离。
    if ((m_viewportHovered || m_viewportFocused) && !ImGui::GetIO().WantTextInput &&
        ImGui::IsKeyPressed(ImGuiKey_F, false) && m_selected >= 0) {
        if (const Renderer::SceneObjectDesc* object =
                renderer.SceneObjectAt(static_cast<size_t>(m_selected))) {
            const glm::mat4 world = renderer.WorldTransform(static_cast<size_t>(m_selected));
            const glm::vec3 center =
                glm::vec3(world * glm::vec4(renderer.MeshBoundsCenter(object->meshIndex), 1.0f));
            const float maxScale =
                std::max({glm::length(glm::vec3(world[0])), glm::length(glm::vec3(world[1])),
                          glm::length(glm::vec3(world[2]))});
            const float radius =
                renderer.MeshBoundsRadius(object->meshIndex) * std::max(maxScale, 1.0e-4f);
            camera.FocusOn(center, std::max(radius * 2.5f, 1.5f));
        }
    }

    // 选中对象包围盒：投影 8 个角并连接 12 条边，多选时逐个绘制。
    if (texture != VK_NULL_HANDLE && (!m_selection.empty() || m_selected >= 0)) {
        std::vector<int> selectedBounds = m_selection;
        if (selectedBounds.empty() && m_selected >= 0) {
            selectedBounds.push_back(m_selected);
        }
        static const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7},
                                         {0, 2}, {1, 3}, {4, 6}, {5, 7},
                                         {0, 4}, {1, 5}, {2, 6}, {3, 7}};
        const glm::mat4 viewProjection = viewCamera.ViewProjection();
        for (int selectedIndex : selectedBounds) {
            if (selectedIndex < 0 ||
                static_cast<size_t>(selectedIndex) >= renderer.SceneObjectCount()) {
                continue;
            }
            const Renderer::SceneObjectDesc* object =
                renderer.SceneObjectAt(static_cast<size_t>(selectedIndex));
            if (object == nullptr) {
                continue;
            }
            const glm::mat4 world = renderer.WorldTransform(static_cast<size_t>(selectedIndex));
            const glm::vec3 boundsMin = renderer.MeshBoundsMin(object->meshIndex);
            const glm::vec3 boundsMax = renderer.MeshBoundsMax(object->meshIndex);
            ImVec2 screenCorners[8];
            bool valid = true;
            for (int i = 0; i < 8 && valid; ++i) {
                const glm::vec3 corner((i & 1) ? boundsMax.x : boundsMin.x,
                                       (i & 2) ? boundsMax.y : boundsMin.y,
                                       (i & 4) ? boundsMax.z : boundsMin.z);
                glm::vec4 clip = viewProjection * world * glm::vec4(corner, 1.0f);
                if (clip.w <= 1.0e-4f) {
                    valid = false;
                    break;
                }
                const glm::vec3 ndc = glm::vec3(clip) / clip.w;
                screenCorners[i] = ImVec2(origin.x + (ndc.x * 0.5f + 0.5f) * avail.x,
                                          origin.y + (ndc.y * 0.5f + 0.5f) * avail.y);
            }
            if (valid) {
                const ImU32 color = selectedIndex == m_selected ? IM_COL32(255, 170, 60, 210)
                                                               : IM_COL32(90, 200, 220, 180);
                for (const auto& edge : edges) {
                    drawList->AddLine(screenCorners[edge[0]], screenCorners[edge[1]], color,
                                      1.5f);
                }
            }
        }
    }

    // 灯光图标：点光/聚光位置圆点，聚光额外绘制方向线。
    if (texture != VK_NULL_HANDLE) {
        const glm::mat4 viewProjection = viewCamera.ViewProjection();
        auto project = [&](const glm::vec3& world, ImVec2& out) -> bool {
            const glm::vec4 clip = viewProjection * glm::vec4(world, 1.0f);
            if (clip.w <= 1.0e-4f) {
                return false;
            }
            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
            out = ImVec2(origin.x + (ndc.x * 0.5f + 0.5f) * avail.x,
                         origin.y + (ndc.y * 0.5f + 0.5f) * avail.y);
            return true;
        };
        std::vector<Renderer::LightDesc>& lights = renderer.Lights();
        for (size_t i = 0; i < lights.size(); ++i) {
            const Renderer::LightDesc& light = lights[i];
            ImVec2 point;
            if (!project(light.position, point)) {
                continue;
            }
            const ImU32 color = ImGui::ColorConvertFloat4ToU32(
                ImVec4(std::clamp(light.color.r, 0.0f, 1.0f), std::clamp(light.color.g, 0.0f, 1.0f),
                       std::clamp(light.color.b, 0.0f, 1.0f), 1.0f));
            const bool selected = m_selected == SelectionForLight(static_cast<int>(i));
            drawList->AddCircleFilled(point, selected ? 8.0f : 5.0f, color);
            drawList->AddCircle(point, selected ? 11.0f : 7.0f,
                                selected ? IM_COL32(255, 220, 90, 255)
                                         : IM_COL32(20, 20, 20, 180),
                                0, 2.0f);
            if (light.type == 2) {
                const glm::vec3 direction = glm::normalize(light.direction);
                ImVec2 end;
                if (project(light.position + direction * std::max(light.range * 0.5f, 1.0f), end)) {
                    drawList->AddLine(point, end, color, selected ? 2.5f : 1.5f);
                }
            }
        }
    }

    // 变换 Gizmo：仅对场景对象生效，拖拽结果直接写回 TRS。
    if (texture != VK_NULL_HANDLE && m_selected >= 0) {
        Renderer::SceneObjectDesc* object = renderer.SceneObjectAt(static_cast<size_t>(m_selected));
        if (object != nullptr) {
            ImGuizmo::SetDrawlist(drawList);
            ImGuizmo::SetRect(origin.x, origin.y, avail.x, avail.y);
            ImGuizmo::SetOrthographic(false);
            // 关闭 ImGuizmo 默认的“轴翻转以提升可见性”行为：
            // 它会让红 X 等轴在相机转到某些角度时突然反向，导致拖拽方向感知混乱。
            ImGuizmo::AllowAxisFlip(false);

            glm::mat4 view = viewCamera.View();
            glm::mat4 projection = viewCamera.Projection();
            // ImGuizmo 期望 Y 轴向上的 NDC，引擎投影已按 Vulkan 翻转，这里还原。
            projection[1][1] *= -1.0f;

            glm::mat4 transform = renderer.WorldTransform(static_cast<size_t>(m_selected));
            const TransformState preState{object->transform.position, object->transform.rotation,
                                          object->transform.scale};
            const bool wasUsing = m_gizmoWasUsing;
            const ImGuizmo::OPERATION operation = m_gizmoMode == 1   ? ImGuizmo::ROTATE
                                                  : m_gizmoMode == 2 ? ImGuizmo::SCALE
                                                                     : ImGuizmo::TRANSLATE;
            const ImGuizmo::MODE mode = m_gizmoLocal ? ImGuizmo::LOCAL : ImGuizmo::WORLD;
            const bool changed = ImGuizmo::Manipulate(
                glm::value_ptr(view), glm::value_ptr(projection), operation, mode,
                glm::value_ptr(transform));
            const bool usingNow = ImGuizmo::IsUsing();

            const bool groupSelection = m_selection.size() > 1 && IsSelected(m_selected);
            // 拖拽开始：记录变换前状态，松开后压入撤销栈。
            if (usingNow && !wasUsing) {
                m_gizmoBefore = preState;
                m_gizmoBeforeIndex = m_selected;
                m_gizmoGroup = groupSelection;
                if (groupSelection) {
                    m_gizmoBeforePrimaryWorld =
                        renderer.WorldTransform(static_cast<size_t>(m_selected));
                    m_gizmoGroupIndices = m_selection;
                    m_gizmoGroupWorld.clear();
                    for (int selectedIndex : m_gizmoGroupIndices) {
                        m_gizmoGroupWorld.push_back(
                            renderer.WorldTransform(static_cast<size_t>(selectedIndex)));
                    }
                    m_gizmoBeforeScene = renderer.SnapshotSceneObjects();
                }
            }
            if (changed) {
                // ImGuizmo 操作的是世界矩阵；有父级时先换算回局部空间再写回 TRS。
                glm::mat4 local = transform;
                const bool hasParent = object->parent >= 0 &&
                                       static_cast<size_t>(object->parent) < renderer.SceneObjectCount();
                glm::mat4 parentWorld(1.0f);
                if (hasParent) {
                    parentWorld = renderer.WorldTransform(static_cast<size_t>(object->parent));
                    if (std::abs(glm::determinant(parentWorld)) > 1.0e-8f) {
                        local = glm::inverse(parentWorld) * transform;
                    }
                }
                glm::vec3 scale(1.0f);
                glm::vec3 translation(0.0f);
                glm::vec3 skew(0.0f);
                glm::vec4 perspective(0.0f);
                glm::quat orientation(1.0f, 0.0f, 0.0f, 0.0f);
                if (glm::decompose(local, scale, orientation, translation, skew, perspective)) {
                    if (m_snapEnabled && m_snapStep > 0.0f) {
                        translation = glm::round(translation / m_snapStep) * m_snapStep;
                        if (m_gizmoMode == 2) {
                            constexpr float kScaleStep = 0.1f;
                            scale = glm::max(glm::round(scale / kScaleStep) * kScaleStep,
                                             glm::vec3(0.01f));
                        }
                    }
                    if (m_gizmoGroup) {
                        // 用吸附后的局部 TRS 重建目标世界矩阵，再求整体增量。
                        glm::mat4 snappedLocal = glm::translate(glm::mat4(1.0f), translation);
                        snappedLocal *= glm::mat4_cast(orientation);
                        snappedLocal = glm::scale(snappedLocal, scale);
                        const glm::mat4 targetWorld =
                            hasParent ? parentWorld * snappedLocal : snappedLocal;
                        const glm::mat4 delta =
                            targetWorld * glm::inverse(m_gizmoBeforePrimaryWorld);
                        // 只变换没有选中祖先的节点，父子同时选中时不会叠加两次。
                        auto hasSelectedAncestor = [&](int index) {
                            const Renderer::SceneObjectDesc* node =
                                renderer.SceneObjectAt(static_cast<size_t>(index));
                            int guard = 0;
                            while (node != nullptr && node->parent >= 0 && guard++ < 64) {
                                if (IsSelected(node->parent)) {
                                    return true;
                                }
                                node = renderer.SceneObjectAt(static_cast<size_t>(node->parent));
                            }
                            return false;
                        };
                        for (size_t k = 0; k < m_gizmoGroupIndices.size(); ++k) {
                            const int selectedIndex = m_gizmoGroupIndices[k];
                            if (selectedIndex == m_selected || selectedIndex < 0 ||
                                static_cast<size_t>(selectedIndex) >= renderer.SceneObjectCount() ||
                                hasSelectedAncestor(selectedIndex)) {
                                continue;
                            }
                            renderer.SetWorldTransform(static_cast<size_t>(selectedIndex),
                                                       delta * m_gizmoGroupWorld[k]);
                        }
                        // 主对象没有选中祖先时直接写回；否则随祖先整体移动。
                        if (!hasSelectedAncestor(m_selected)) {
                            object->transform.position = translation;
                            object->transform.rotation = Renderer::EulerDegreesYXZ(orientation);
                            object->transform.scale = scale;
                        }
                    } else {
                        object->transform.position = translation;
                        object->transform.rotation = Renderer::EulerDegreesYXZ(orientation);
                        object->transform.scale = scale;
                    }
                }
            }
            if (!usingNow && wasUsing && m_gizmoBeforeIndex >= 0) {
                if (m_gizmoGroup) {
                    PushSceneUndo(renderer, std::move(m_gizmoBeforeScene));
                    m_gizmoGroup = false;
                    m_gizmoGroupIndices.clear();
                    m_gizmoGroupWorld.clear();
                    m_gizmoBeforeScene.clear();
                } else {
                    Renderer::SceneObjectDesc* edited =
                        renderer.SceneObjectAt(static_cast<size_t>(m_gizmoBeforeIndex));
                    if (edited != nullptr) {
                        TransformUndo entry;
                        entry.index = m_gizmoBeforeIndex;
                        entry.before = m_gizmoBefore;
                        entry.after = {edited->transform.position, edited->transform.rotation,
                                       edited->transform.scale};
                        const bool moved =
                            glm::length(entry.after.position - entry.before.position) > 1.0e-6f ||
                            glm::length(entry.after.rotation - entry.before.rotation) > 1.0e-4f ||
                            glm::length(entry.after.scale - entry.before.scale) > 1.0e-6f;
                        if (moved) {
                            m_undoStack.push_back(entry);
                            m_redoStack.clear();
                        }
                    }
                }
                m_gizmoBeforeIndex = -1;
            }
            m_gizmoWasUsing = usingNow;
        } else {
            m_gizmoWasUsing = false;
        }
    }

    // 灯光 Gizmo：点光/聚光只能平移位置。
    const int gizmoLightIndex = LightIndexForSelection(m_selected);
    if (texture != VK_NULL_HANDLE && gizmoLightIndex >= 0) {
        std::vector<Renderer::LightDesc>& lights = renderer.Lights();
        if (gizmoLightIndex < static_cast<int>(lights.size())) {
            Renderer::LightDesc& light = lights[static_cast<size_t>(gizmoLightIndex)];
            ImGuizmo::SetDrawlist(drawList);
            ImGuizmo::SetRect(origin.x, origin.y, avail.x, avail.y);
            ImGuizmo::SetOrthographic(false);
            // 关闭 ImGuizmo 默认的“轴翻转以提升可见性”行为：
            // 它会让红 X 等轴在相机转到某些角度时突然反向，导致拖拽方向感知混乱。
            ImGuizmo::AllowAxisFlip(false);

            glm::mat4 view = viewCamera.View();
            glm::mat4 projection = viewCamera.Projection();
            projection[1][1] *= -1.0f;

            glm::mat4 transform = glm::translate(glm::mat4(1.0f), light.position);
            const bool wasUsing = m_gizmoWasUsing;
            const bool changed = ImGuizmo::Manipulate(
                glm::value_ptr(view), glm::value_ptr(projection), ImGuizmo::TRANSLATE,
                m_gizmoLocal ? ImGuizmo::LOCAL : ImGuizmo::WORLD, glm::value_ptr(transform));
            const bool usingNow = ImGuizmo::IsUsing();
            if (usingNow && !wasUsing) {
                m_gizmoBeforeLightIndex = gizmoLightIndex;
                m_gizmoBeforeLightPosition = light.position;
            }
            if (changed) {
                glm::vec3 translation = glm::vec3(transform[3]);
                if (m_snapEnabled && m_snapStep > 0.0f) {
                    translation = glm::round(translation / m_snapStep) * m_snapStep;
                }
                light.position = translation;
            }
            if (!usingNow && wasUsing && m_gizmoBeforeLightIndex >= 0) {
                const std::vector<Renderer::LightDesc> after = renderer.SnapshotLights();
                if (m_gizmoBeforeLightIndex < static_cast<int>(after.size()) &&
                    glm::length(after[static_cast<size_t>(m_gizmoBeforeLightIndex)].position -
                                m_gizmoBeforeLightPosition) > 1.0e-6f) {
                    std::vector<Renderer::LightDesc> before = after;
                    before[static_cast<size_t>(m_gizmoBeforeLightIndex)].position =
                        m_gizmoBeforeLightPosition;
                    PushLightUndo(renderer, std::move(before));
                }
                m_gizmoBeforeLightIndex = -1;
            }
            m_gizmoWasUsing = usingNow;
        }
    }

    // 视口左上角的 Gizmo 模式小工具栏。
    if (texture != VK_NULL_HANDLE) {
        ImGui::SetCursorScreenPos(ImVec2(origin.x + 8.0f, origin.y + 44.0f));
        const char* labels[3] = {Icons::Move, Icons::Rotate, Icons::Scale};
        const char* tips[3] = {"移动 (W)", "旋转 (E)", "缩放 (R)"};
        for (int i = 0; i < 3; ++i) {
            if (i > 0) {
                ImGui::SameLine(0.0f, 2.0f);
            }
            const bool active = m_gizmoMode == i;
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button,
                                      ImGui::GetStyle().Colors[ImGuiCol_SliderGrab]);
            }
            if (ImGui::SmallButton(labels[i])) {
                m_gizmoMode = i;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", tips[i]);
            }
            if (active) {
                ImGui::PopStyleColor();
            }
        }
        ImGui::SameLine(0.0f, 8.0f);
        if (ImGui::SmallButton(m_gizmoLocal ? "Local" : "World")) {
            m_gizmoLocal = !m_gizmoLocal;
        }
        ImGui::SameLine(0.0f, 8.0f);
        if (ImGui::SmallButton(Icons::Magnet)) {
            m_snapEnabled = !m_snapEnabled;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("吸附");
        }
        if (m_snapEnabled) {
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::SetNextItemWidth(70.0f);
            ImGui::DragFloat("##snapStep", &m_snapStep, 0.05f, 0.05f, 10.0f, "%.2f");
        }
        ImGui::SameLine(0.0f, 8.0f);
        if (ImGui::SmallButton(Icons::Grid)) {
            renderer.Settings().grid = !renderer.Settings().grid;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("网格");
        }
        ImGui::SameLine(0.0f, 8.0f);
        if (ImGui::SmallButton(m_renderPaused ? Icons::Play : Icons::Pause)) {
            m_renderPaused = !m_renderPaused;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(m_renderPaused ? "继续" : "暂停");
        }
        ImGui::SameLine(0.0f, 8.0f);
        char scaleLabel[16];
        std::snprintf(scaleLabel, sizeof(scaleLabel), "%d%%",
                      static_cast<int>(m_viewportScale * 100.0f));
        if (ImGui::SmallButton(scaleLabel)) {
            m_viewportScale = m_viewportScale > 0.9f ? 0.5f : (m_viewportScale < 0.6f ? 0.75f : 1.0f);
        }

        // 视口相机：编辑相机或场景中的摄像机（主摄像机带 Main 标记）。
        ImGui::SetCursorScreenPos(ImVec2(origin.x + 8.0f, origin.y + 74.0f));
        std::string viewCameraLabel = "编辑相机";
        if (m_viewCameraObject >= 0) {
            const Renderer::SceneObjectDesc* activeCamera =
                renderer.SceneObjectAt(static_cast<size_t>(m_viewCameraObject));
            if (activeCamera != nullptr) {
                viewCameraLabel = activeCamera->name.empty() ? "摄像机" : activeCamera->name;
                if (const Renderer::CameraComponent* sceneCamera = activeCamera->GetCamera()) {
                    if (sceneCamera->isMain) {
                        viewCameraLabel += " (Main)";
                    }
                }
            }
        }
        ImGui::SetNextItemWidth(170.0f);
        if (ImGui::BeginCombo("##viewCamera", viewCameraLabel.c_str())) {
            if (ImGui::Selectable("编辑相机", m_viewCameraObject < 0)) {
                m_viewCameraObject = -1;
            }
            for (size_t i = 0; i < renderer.SceneObjectCount(); ++i) {
                const Renderer::SceneObjectDesc* object = renderer.SceneObjectAt(i);
                if (object == nullptr || !object->IsCamera()) {
                    continue;
                }
                std::string label = object->name.empty() ? "摄像机" : object->name;
                if (object->GetCamera()->isMain) {
                    label += " (Main)";
                }
                if (ImGui::Selectable(label.c_str(), m_viewCameraObject == static_cast<int>(i))) {
                    m_viewCameraObject = static_cast<int>(i);
                }
            }
            ImGui::EndCombo();
        }
    }

    char info[160];
    std::snprintf(info, sizeof(info), "Perspective  |  %dx%d (%.0f%%)  |  %.0f FPS%s",
                  renderer.ViewportExtent().width, renderer.ViewportExtent().height,
                  static_cast<double>(m_viewportScale) * 100.0, fps,
                  m_renderPaused ? "  [Paused]" : "");
    drawList->AddText(ImVec2(origin.x + 10.0f, origin.y + 8.0f), IM_COL32(235, 235, 235, 235), info);

    const glm::vec3 position = viewCamera.Position();
    std::snprintf(info, sizeof(info), "Cam  %.2f  %.2f  %.2f", position.x, position.y, position.z);
    drawList->AddText(ImVec2(origin.x + 10.0f, origin.y + 26.0f), IM_COL32(200, 200, 200, 200), info);

    // 右下角坐标轴指示器。
    {
        const float axisSize = 28.0f;
        const ImVec2 center(origin.x + avail.x - 44.0f, origin.y + avail.y - 44.0f);
        drawList->AddCircleFilled(center, axisSize + 10.0f, IM_COL32(18, 20, 24, 130));
        const glm::vec3 forward = viewCamera.Forward();
        glm::vec3 right = glm::cross(forward, glm::vec3(0.0f, 1.0f, 0.0f));
        if (glm::length(right) < 1.0e-4f) {
            right = glm::vec3(1.0f, 0.0f, 0.0f);
        }
        right = glm::normalize(right);
        const glm::vec3 up = glm::normalize(glm::cross(right, forward));
        auto drawAxis = [&](const glm::vec3& axis, ImU32 color, const char* label) {
            const float dx = glm::dot(axis, right);
            const float dy = -glm::dot(axis, up);
            const ImVec2 end(center.x + dx * axisSize, center.y + dy * axisSize);
            drawList->AddLine(center, end, color, 2.0f);
            drawList->AddText(ImVec2(end.x - 4.0f, end.y - 7.0f), color, label);
        };
        drawAxis(glm::vec3(1.0f, 0.0f, 0.0f), IM_COL32(230, 72, 72, 255), "X");
        drawAxis(glm::vec3(0.0f, 1.0f, 0.0f), IM_COL32(92, 210, 92, 255), "Y");
        drawAxis(glm::vec3(0.0f, 0.0f, 1.0f), IM_COL32(84, 142, 240, 255), "Z");
    }

    renderer.SetRenderPaused(m_renderPaused);
    ImGui::PopStyleVar();
    ImGui::End();
}


} // namespace vke
