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

void EditorUI::DrawHierarchy(Renderer& renderer) {
    if (!ImGui::Begin("Hierarchy", &m_showHierarchy)) {
        ImGui::End();
        return;
    }

    const std::string newLabel = std::string(Icons::Plus) + " 新建";
    const std::string copyLabel = std::string(Icons::Copy) + " 复制";
    const std::string deleteLabel = std::string(Icons::Trash) + " 删除";
    if (ImGui::Button(newLabel.c_str())) {
        std::vector<Renderer::SceneObjectDesc> before = renderer.SnapshotSceneObjects();
        const int index = renderer.AddSceneObject();
        if (index >= 0) {
            PushSceneUndo(renderer, std::move(before));
            SelectOnly(index);
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(m_selection.empty() && m_selected < 0);
    if (ImGui::Button(copyLabel.c_str())) {
        DuplicateSelected(renderer);
    }
    ImGui::SameLine();
    if (ImGui::Button(deleteLabel.c_str())) {
        DeleteSelected(renderer);
    }
    ImGui::EndDisabled();
    ImGui::SetNextItemWidth(-1.0f);
    static const std::string filterHint = std::string(Icons::Search) + " 搜索对象...";
    ImGui::InputTextWithHint("##filter", filterHint.c_str(), m_hierarchyFilter,
                            sizeof(m_hierarchyFilter));

    ImGui::TextDisabled((std::string(Icons::Sitemap) + "  Scene").c_str());
    ImGui::Separator();

    // 层级列表行更紧凑：缩小行内边距与行距，并收窄子级缩进，
    // 让一屏能容纳更多对象（仅作用于下方树状列表，不影响其它界面）。
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 2.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 2.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, 12.0f);

    const size_t count = renderer.SceneObjectCount();
    // 先按 parent 构建子节点表，再递归绘制。
    std::vector<std::vector<int>> children(count);
    std::vector<int> roots;
    for (size_t i = 0; i < count; ++i) {
        const Renderer::SceneObjectDesc* object = renderer.SceneObjectAt(i);
        if (object == nullptr) {
            continue;
        }
        const int parent = object->parent;
        if (parent >= 0 && static_cast<size_t>(parent) < count) {
            children[static_cast<size_t>(parent)].push_back(static_cast<int>(i));
        } else {
            roots.push_back(static_cast<int>(i));
        }
    }

    // 搜索过滤：父节点只要自身或任一后代匹配就保留。
    const std::string filter = ToLower(m_hierarchyFilter);
    std::vector<int> matchState(count, -1);
    std::function<bool(int)> matches = [&](int index) -> bool {
        if (index < 0 || static_cast<size_t>(index) >= count) {
            return false;
        }
        if (matchState[static_cast<size_t>(index)] >= 0) {
            return matchState[static_cast<size_t>(index)] != 0;
        }
        const Renderer::SceneObjectDesc* object =
            renderer.SceneObjectAt(static_cast<size_t>(index));
        bool result = object != nullptr &&
                      (filter.empty() || ToLower(object->name).find(filter) != std::string::npos);
        for (int child : children[static_cast<size_t>(index)]) {
            result = result || matches(child);
        }
        matchState[static_cast<size_t>(index)] = result ? 1 : 0;
        return result;
    };

    // 改挂父级时保持世界变换不变，避免对象瞬间跳位。
    auto reparent = [&](int child, int newParent) {
        if (child < 0 || static_cast<size_t>(child) >= renderer.SceneObjectCount()) {
            return;
        }
        Renderer::SceneObjectDesc* object = renderer.SceneObjectAt(static_cast<size_t>(child));
        if (object == nullptr || object->parent == newParent) {
            return;
        }
        std::vector<Renderer::SceneObjectDesc> before = renderer.SnapshotSceneObjects();
        const int oldParent = object->parent;
        const glm::mat4 world = renderer.WorldTransform(static_cast<size_t>(child));
        if (!renderer.SetParent(static_cast<size_t>(child), newParent)) {
            return;
        }
        if (!renderer.SetWorldTransform(static_cast<size_t>(child), world)) {
            renderer.SetParent(static_cast<size_t>(child), oldParent);
            return;
        }
        PushSceneUndo(renderer, std::move(before));
    };

    // 新建节点统一走层级右键菜单：空物体 / 基本几何体 / 摄像机 / 灯光。
    auto addLight = [&](bool spot) {
        std::vector<Renderer::LightDesc> before = renderer.SnapshotLights();
        Renderer::LightDesc light;
        if (spot) {
            light.type = 2;
            light.position = glm::vec3(-2.0f, 4.0f, 0.0f);
            light.direction = glm::vec3(0.0f, -1.0f, 0.0f);
            light.color = glm::vec3(0.4f, 0.7f, 1.0f);
            light.intensity = 30.0f;
            light.range = 16.0f;
            light.innerConeDeg = 15.0f;
            light.outerConeDeg = 28.0f;
        } else {
            light.type = 1;
            light.position = glm::vec3(2.0f, 3.0f, 2.0f);
            light.color = glm::vec3(1.0f, 0.6f, 0.3f);
            light.intensity = 20.0f;
            light.range = 12.0f;
        }
        renderer.Lights().push_back(light);
        PushLightUndo(renderer, std::move(before));
        ClearSelection();
        m_selected = SelectionForLight(static_cast<int>(renderer.Lights().size()) - 1);
    };

    auto addEmptyObject = [&](const char* name, int kind) {
        std::vector<Renderer::SceneObjectDesc> before = renderer.SnapshotSceneObjects();
        const int index = renderer.AddEmptySceneObject(name, kind);
        if (index < 0) {
            return;
        }
        PushSceneUndo(renderer, std::move(before));
        SelectOnly(index);
    };

    auto addPrimitive = [&](int type) {
        std::vector<Renderer::SceneObjectDesc> before = renderer.SnapshotSceneObjects();
        const int index = renderer.AddPrimitiveObject(type);
        if (index < 0) {
            return;
        }
        PushSceneUndo(renderer, std::move(before));
        SelectOnly(index);
    };

    auto drawCreateMenu = [&]() {
        if (ImGui::BeginMenu("新建")) {
            if (ImGui::MenuItem("空物体")) {
                addEmptyObject("空物体", 1);
            }
            if (ImGui::BeginMenu("基本几何体")) {
                if (ImGui::MenuItem("立方体")) {
                    addPrimitive(0);
                }
                if (ImGui::MenuItem("球体")) {
                    addPrimitive(1);
                }
                if (ImGui::MenuItem("平面")) {
                    addPrimitive(2);
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("摄像机")) {
                std::vector<Renderer::SceneObjectDesc> before = renderer.SnapshotSceneObjects();
                const int cameraIndex = renderer.AddEmptySceneObject("摄像机", 2);
                if (cameraIndex >= 0) {
                    if (Renderer::SceneObjectDesc* cameraObject =
                            renderer.SceneObjectAt(static_cast<size_t>(cameraIndex))) {
                        cameraObject->transform.position = m_lastEditorCameraPosition;
                        // 对象欧拉角 (pitch, yaw, roll) 与相机 yaw/pitch 的换算。
                        cameraObject->transform.rotation = glm::vec3(
                            m_lastEditorCameraPitch, -(m_lastEditorCameraYaw + 90.0f), 0.0f);
                    }
                    // 场景第一台摄像机自动成为主摄像机。
                    if (renderer.MainCameraIndex() < 0) {
                        renderer.SetMainCamera(cameraIndex);
                    }
                    PushSceneUndo(renderer, std::move(before));
                    SelectOnly(cameraIndex);
                }
            }
            if (ImGui::MenuItem("贴花")) {
                std::vector<Renderer::SceneObjectDesc> before = renderer.SnapshotSceneObjects();
                const int decalIndex = renderer.AddDecalSceneObject("贴花");
                if (decalIndex >= 0) {
                    if (Renderer::SceneObjectDesc* decalObject =
                            renderer.SceneObjectAt(static_cast<size_t>(decalIndex))) {
                        // 默认放在地面附近，便于直接观察。
                        decalObject->transform.position = glm::vec3(0.0f, -0.35f, 0.0f);
                    }
                    PushSceneUndo(renderer, std::move(before));
                    SelectOnly(decalIndex);
                }
            }
            if (ImGui::BeginMenu("灯光")) {
                if (ImGui::MenuItem("点光源")) {
                    addLight(false);
                }
                if (ImGui::MenuItem("聚光源")) {
                    addLight(true);
                }
                if (ImGui::MenuItem("方向光（场景唯一）")) {
                    ClearSelection();
                    m_selected = kLightSelection;
                }
                ImGui::EndMenu();
            }
            ImGui::EndMenu();
        }
    };

    constexpr const char* kObjectPayload = "VKE_SCENE_OBJECT";
    constexpr const char* kAssetPayload = "VKE_ASSET_PATH";

    auto acceptObjectDrop = [&](int newParent) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kObjectPayload)) {
            if (payload->DataSize == static_cast<int>(sizeof(int))) {
                reparent(*static_cast<const int*>(payload->Data), newParent);
            }
        }
    };

    // 从 Assets 拖入模型：追加到场景根节点。
    auto acceptAssetDrop = [&]() {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kAssetPayload)) {
            const std::string path(static_cast<const char*>(payload->Data));
            if (!IsModelExtension(ToLower(std::filesystem::path(path).extension().string()))) {
                return;
            }
            std::vector<Renderer::SceneObjectDesc> before = renderer.SnapshotSceneObjects();
            if (renderer.AppendModelFromFile(path)) {
                PushSceneUndo(renderer, std::move(before));
                const int last = static_cast<int>(renderer.SceneObjectCount()) - 1;
                if (last >= 0) {
                    SelectOnly(last);
                }
            }
        }
    };

    std::function<void(int)> drawNode = [&](int index) {
        Renderer::SceneObjectDesc* object = renderer.SceneObjectAt(static_cast<size_t>(index));
        if (object == nullptr) {
            return;
        }
        ImGui::PushID(index);

        bool visible = object->visible;
        if (ImGui::Checkbox("##visible", &visible)) {
            std::vector<Renderer::SceneObjectDesc> before = renderer.SnapshotSceneObjects();
            object->visible = visible;
            PushSceneUndo(renderer, std::move(before));
        }
        ImGui::SameLine();

        const bool hasChildren = !children[static_cast<size_t>(index)].empty();
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow |
                                   ImGuiTreeNodeFlags_SpanAvailWidth |
                                   ImGuiTreeNodeFlags_DefaultOpen;
        if (IsSelected(index) || m_selected == index) {
            flags |= ImGuiTreeNodeFlags_Selected;
        }
        if (!hasChildren) {
            flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
        }
        std::string label = object->name.empty() ? "(unnamed)" : object->name;
        const Renderer::CameraComponent* nodeCamera = object->GetCamera();
        // 主摄像机在层级中标注，和普通对象区分。
        if (nodeCamera != nullptr && nodeCamera->isMain) {
            label += "  (Main)";
        }
        const char* objectIcon = Icons::Cube;
        if (nodeCamera != nullptr) {
            objectIcon = Icons::Camera;
        } else if (object->meshIndex == Renderer::kInvalidMesh) {
            objectIcon = Icons::Square;
        }
        const std::string display = std::string(objectIcon) + "  " + label;
        const bool open = ImGui::TreeNodeEx(display.c_str(), flags);
        if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
            const ImGuiIO& io = ImGui::GetIO();
            if (io.KeyCtrl) {
                ToggleSelected(index);
            } else if (io.KeyShift) {
                SelectRange(index, count);
            } else {
                SelectOnly(index);
            }
        }

        // 拖拽源：payload 为对象索引。
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload(kObjectPayload, &index, sizeof(int));
            ImGui::TextUnformatted(label.c_str());
            ImGui::EndDragDropSource();
        }
        // 拖到本节点：成为其子级（SetParent 会拒绝自指与成环）。
        if (ImGui::BeginDragDropTarget()) {
            acceptObjectDrop(index);
            acceptAssetDrop();
            ImGui::EndDragDropTarget();
        }
        if (ImGui::BeginPopupContextItem()) {
            // 删除/复制可能使 object 指针失效，先缓存父级信息。
            const bool hasParent = object->parent >= 0;
            if (ImGui::MenuItem("复制")) {
                if (!IsSelected(index)) {
                    SelectOnly(index);
                }
                DuplicateSelected(renderer);
            }
            if (ImGui::MenuItem("删除")) {
                if (!IsSelected(index)) {
                    SelectOnly(index);
                }
                DeleteSelected(renderer);
            }
            if (object->IsCamera()) {
                const bool isMain = object->GetCamera()->isMain;
                if (ImGui::MenuItem(isMain ? "取消主摄像机" : "设为主摄像机")) {
                    std::vector<Renderer::SceneObjectDesc> before = renderer.SnapshotSceneObjects();
                    renderer.SetMainCamera(isMain ? -1 : index);
                    PushSceneUndo(renderer, std::move(before));
                }
            }
            if (hasParent && ImGui::MenuItem("清除父级")) {
                reparent(index, -1);
            }
            ImGui::EndPopup();
        }

        if (open && hasChildren) {
            for (int child : children[static_cast<size_t>(index)]) {
                if (matches(child)) {
                    drawNode(child);
                }
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    };

    const bool sceneOpen =
        ImGui::TreeNodeEx("Scene", ImGuiTreeNodeFlags_DefaultOpen |
                                       ImGuiTreeNodeFlags_SpanAvailWidth);
    // 场景根节点右键同样可以打开新建菜单。
    if (ImGui::BeginPopupContextItem("##scene_create")) {
        drawCreateMenu();
        ImGui::EndPopup();
    }
    if (sceneOpen) {
        // 拖到 Scene 根节点：解除父级或追加模型。
        if (ImGui::BeginDragDropTarget()) {
            acceptObjectDrop(-1);
            acceptAssetDrop();
            ImGui::EndDragDropTarget();
        }
        for (int root : roots) {
            if (matches(root)) {
                drawNode(root);
            }
        }

        // 灯光与普通对象使用同一套行样式：可见性勾选 + 图标 + 名称。
        auto lightMatches = [&](const std::string& name) {
            return filter.empty() || ToLower(name).find(filter) != std::string::npos;
        };
        auto lightRowFlags = [&](bool selected) {
            ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth |
                                       ImGuiTreeNodeFlags_Leaf |
                                       ImGuiTreeNodeFlags_NoTreePushOnOpen;
            if (selected) {
                flags |= ImGuiTreeNodeFlags_Selected;
            }
            return flags;
        };

        if (lightMatches("方向光")) {
            ImGui::PushID(900000);
            Renderer::DebugSettings& settings = renderer.Settings();
            bool sunEnabled = settings.sunEnabled;
            if (ImGui::Checkbox("##visible", &sunEnabled)) {
                settings.sunEnabled = sunEnabled;
            }
            ImGui::SameLine();
            const std::string label = std::string(Icons::Light) + "  方向光";
            ImGui::TreeNodeEx(label.c_str(), lightRowFlags(m_selected == kLightSelection));
            if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
                ClearSelection();
                m_selected = kLightSelection;
            }
            ImGui::PopID();
        }

        std::vector<Renderer::LightDesc>& sceneLights = renderer.Lights();
        for (size_t i = 0; i < sceneLights.size();) {
            const std::string name =
                (sceneLights[i].type == 2 ? "聚光源 " : "点光源 ") + std::to_string(i);
            if (!lightMatches(name)) {
                ++i;
                continue;
            }
            ImGui::PushID(static_cast<int>(i) + 100000);
            Renderer::LightDesc& light = sceneLights[i];
            bool enabled = light.enabled;
            if (ImGui::Checkbox("##visible", &enabled)) {
                std::vector<Renderer::LightDesc> before = renderer.SnapshotLights();
                light.enabled = enabled;
                PushLightUndo(renderer, std::move(before));
            }
            ImGui::SameLine();
            const std::string label = std::string(Icons::Light) + "  " + name;
            ImGui::TreeNodeEx(label.c_str(),
                              lightRowFlags(m_selected ==
                                            SelectionForLight(static_cast<int>(i))));
            if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
                ClearSelection();
                m_selected = SelectionForLight(static_cast<int>(i));
            }
            bool removed = false;
            if (ImGui::BeginPopupContextItem("##light_menu")) {
                if (ImGui::MenuItem("删除")) {
                    std::vector<Renderer::LightDesc> before = renderer.SnapshotLights();
                    sceneLights.erase(sceneLights.begin() + static_cast<std::ptrdiff_t>(i));
                    PushLightUndo(renderer, std::move(before));
                    const int selectedLight = LightIndexForSelection(m_selected);
                    if (selectedLight == static_cast<int>(i)) {
                        m_selected = kNoSelection;
                    } else if (selectedLight > static_cast<int>(i)) {
                        m_selected += 1; // 选择编码随索引前移
                    }
                    removed = true;
                }
                ImGui::EndPopup();
            }
            ImGui::PopID();
            if (!removed) {
                ++i;
            }
        }
        ImGui::TreePop();
    }

    ImGui::PopStyleVar(3);

    // 空白处右键：统一的“新建”菜单。
    if (ImGui::BeginPopupContextWindow("##hierarchy_create",
                                       ImGuiPopupFlags_MouseButtonRight |
                                           ImGuiPopupFlags_NoOpenOverItems)) {
        drawCreateMenu();
        ImGui::EndPopup();
    }

    ImGui::End();
}


} // namespace vke
