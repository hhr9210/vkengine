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

void EditorUI::UndoTransform(Renderer& renderer) {
    if (m_undoStack.empty()) {
        return;
    }
    const TransformUndo entry = m_undoStack.back();
    m_undoStack.pop_back();
    if (entry.sceneSnapshot) {
        renderer.RestoreSceneObjects(entry.beforeScene);
        m_selection.clear();
        if (m_selected >= static_cast<int>(renderer.SceneObjectCount())) {
            m_selected = kNoSelection;
            m_selectionAnchor = -1;
        } else if (m_selected >= 0) {
            m_selection.push_back(m_selected);
            m_selectionAnchor = m_selected;
        }
    } else if (entry.lightSnapshot) {
        renderer.RestoreLights(entry.beforeLights);
        const int lightIndex = LightIndexForSelection(m_selected);
        if (lightIndex >= static_cast<int>(renderer.Lights().size())) {
            m_selected = kNoSelection;
        }
    } else if (Renderer::SceneObjectDesc* object =
                   renderer.SceneObjectAt(static_cast<size_t>(entry.index))) {
        object->transform.position = entry.before.position;
        object->transform.rotation = entry.before.rotation;
        object->transform.scale = entry.before.scale;
        m_selected = entry.index;
    }
    m_redoStack.push_back(entry);
}

void EditorUI::RedoTransform(Renderer& renderer) {
    if (m_redoStack.empty()) {
        return;
    }
    const TransformUndo entry = m_redoStack.back();
    m_redoStack.pop_back();
    if (entry.sceneSnapshot) {
        renderer.RestoreSceneObjects(entry.afterScene);
        m_selection.clear();
        if (m_selected >= static_cast<int>(renderer.SceneObjectCount())) {
            m_selected = kNoSelection;
            m_selectionAnchor = -1;
        } else if (m_selected >= 0) {
            m_selection.push_back(m_selected);
            m_selectionAnchor = m_selected;
        }
    } else if (entry.lightSnapshot) {
        renderer.RestoreLights(entry.afterLights);
        const int lightIndex = LightIndexForSelection(m_selected);
        if (lightIndex >= static_cast<int>(renderer.Lights().size())) {
            m_selected = kNoSelection;
        }
    } else if (Renderer::SceneObjectDesc* object =
                   renderer.SceneObjectAt(static_cast<size_t>(entry.index))) {
        object->transform.position = entry.after.position;
        object->transform.rotation = entry.after.rotation;
        object->transform.scale = entry.after.scale;
        m_selected = entry.index;
    }
    m_undoStack.push_back(entry);
}

void EditorUI::PushSceneUndo(Renderer& renderer,
                             std::vector<Renderer::SceneObjectDesc> before) {
    TransformUndo entry;
    entry.sceneSnapshot = true;
    entry.afterScene = renderer.SnapshotSceneObjects();
    // 结构未变化时不产生撤销记录。
    if (before.size() == entry.afterScene.size()) {
        bool same = true;
        for (size_t i = 0; i < before.size() && same; ++i) {
            const Renderer::SceneObjectDesc& a = before[i];
            const Renderer::SceneObjectDesc& b = entry.afterScene[i];
            same = a.parent == b.parent && a.visible == b.visible &&
                   a.meshIndex == b.meshIndex && a.materialIndex == b.materialIndex &&
                   a.transform.position == b.transform.position &&
                   a.transform.rotation == b.transform.rotation &&
                   a.transform.scale == b.transform.scale && a.name == b.name;
        }
        if (same) {
            return;
        }
    }
    entry.beforeScene = std::move(before);
    m_undoStack.push_back(std::move(entry));
    m_redoStack.clear();
}

void EditorUI::PushLightUndo(Renderer& renderer, std::vector<Renderer::LightDesc> before) {
    TransformUndo entry;
    entry.lightSnapshot = true;
    entry.beforeLights = std::move(before);
    entry.afterLights = renderer.SnapshotLights();
    m_undoStack.push_back(std::move(entry));
    m_redoStack.clear();
}

void EditorUI::SelectOnly(int index) {
    m_selection.clear();
    if (index >= 0) {
        m_selection.push_back(index);
    }
    m_selected = index;
    m_selectionAnchor = index;
}

void EditorUI::ToggleSelected(int index) {
    if (index < 0) {
        return;
    }
    const auto found = std::find(m_selection.begin(), m_selection.end(), index);
    if (found != m_selection.end()) {
        m_selection.erase(found);
        if (m_selected == index) {
            m_selected = m_selection.empty() ? kNoSelection : m_selection.back();
        }
    } else {
        m_selection.push_back(index);
        m_selected = index;
    }
    m_selectionAnchor = index;
}

void EditorUI::SelectRange(int index, size_t count) {
    if (index < 0 || static_cast<size_t>(index) >= count) {
        return;
    }
    int anchor = m_selectionAnchor;
    if (anchor < 0 || static_cast<size_t>(anchor) >= count) {
        anchor = index;
    }
    m_selection.clear();
    const int begin = std::min(anchor, index);
    const int end = std::max(anchor, index);
    for (int i = begin; i <= end; ++i) {
        m_selection.push_back(i);
    }
    m_selected = index;
}

void EditorUI::ClearSelection() {
    m_selection.clear();
    m_selectionAnchor = -1;
    m_selected = kNoSelection;
}

bool EditorUI::IsSelected(int index) const {
    return std::find(m_selection.begin(), m_selection.end(), index) != m_selection.end();
}

void EditorUI::DuplicateSelected(Renderer& renderer) {
    std::vector<int> indices = m_selection;
    if (indices.empty() && m_selected >= 0) {
        indices.push_back(m_selected);
    }
    std::sort(indices.begin(), indices.end());
    if (indices.empty()) {
        return;
    }
    std::vector<Renderer::SceneObjectDesc> before = renderer.SnapshotSceneObjects();
    std::vector<int> created;
    for (int index : indices) {
        if (index < 0 || static_cast<size_t>(index) >= renderer.SceneObjectCount()) {
            continue;
        }
        const int copy = renderer.DuplicateSceneObject(static_cast<size_t>(index));
        if (copy >= 0) {
            created.push_back(copy);
        }
    }
    if (!created.empty()) {
        PushSceneUndo(renderer, std::move(before));
        m_selection = created;
        m_selected = created.back();
        m_selectionAnchor = m_selected;
    }
}

void EditorUI::DeleteSelected(Renderer& renderer) {
    std::vector<int> indices = m_selection;
    if (indices.empty() && m_selected >= 0) {
        indices.push_back(m_selected);
    }
    if (indices.empty()) {
        return;
    }
    // 从后往前删除，避免索引前移影响后续目标。
    std::sort(indices.begin(), indices.end(), std::greater<int>());
    std::vector<Renderer::SceneObjectDesc> before = renderer.SnapshotSceneObjects();
    bool removed = false;
    for (int index : indices) {
        if (index >= 0 && static_cast<size_t>(index) < renderer.SceneObjectCount() &&
            renderer.RemoveSceneObject(static_cast<size_t>(index))) {
            removed = true;
        }
    }
    if (removed) {
        PushSceneUndo(renderer, std::move(before));
        ClearSelection();
    }
}

void EditorUI::LoadRecentScenes() {
    m_recentScenes.clear();
    std::ifstream file("recent-scenes.txt");
    std::string line;
    while (std::getline(file, line) && m_recentScenes.size() < 8) {
        if (!line.empty()) {
            m_recentScenes.push_back(line);
        }
    }
}

void EditorUI::SaveRecentScenes() {
    std::ofstream file("recent-scenes.txt", std::ios::out | std::ios::trunc);
    if (!file.is_open()) {
        return;
    }
    for (const std::string& path : m_recentScenes) {
        file << path << '\n';
    }
}

void EditorUI::AddRecentScene(const std::string& path) {
    if (path.empty()) {
        return;
    }
    m_recentScenes.erase(std::remove(m_recentScenes.begin(), m_recentScenes.end(), path),
                         m_recentScenes.end());
    m_recentScenes.insert(m_recentScenes.begin(), path);
    if (m_recentScenes.size() > 8) {
        m_recentScenes.resize(8);
    }
    SaveRecentScenes();
}


} // namespace vke
