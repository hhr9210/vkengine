#pragma once

#include "core/Log.h"
#include "renderer/Renderer.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace vke {

class Camera;

// UE / Unity 风格的编辑器界面：菜单栏 + 可停靠面板 + 状态栏。
class EditorUI {
public:
    void Init(Renderer& renderer);
    void Draw(Renderer& renderer, Camera& camera, float fps, float frameMs);

    bool ViewportHovered() const { return m_viewportHovered; }
    bool ViewportFocused() const { return m_viewportFocused; }
    // Gizmo 正在使用或鼠标悬停其上时，应暂停相机控制。
    bool GizmoActive() const;
    // 暂停渲染时相机也停止更新。
    bool RenderPaused() const { return m_renderPaused; }
    // 视口渲染相机：-1 使用编辑相机，否则为场景摄像机对象索引。
    int ViewCameraObject() const { return m_viewCameraObject; }
    bool SceneCameraActive() const { return m_viewCameraObject >= 0; }
    float ViewportAspect() const { return m_viewportAspect; }

private:
    struct AssetEntry {
        std::filesystem::path path;
        std::string name;
        std::string extension;
        std::string folder;
        bool isImage = false;
        bool isModel = false;
        uint64_t fileSize = 0;
        uint32_t imageWidth = 0;
        uint32_t imageHeight = 0;
        uint32_t primitives = 0;
        uint32_t materials = 0;
        uint32_t instances = 0;
    };

    void DrawMenuBar(Renderer& renderer);
    void DrawSceneFileDialogs(Renderer& renderer);
    void DrawHierarchy(Renderer& renderer);
    void DrawViewport(Renderer& renderer, Camera& camera, float fps);
    void DrawInspector(Renderer& renderer);
    // 全局渲染配置独立窗口（质量预设 + 分组设置）。
    void DrawRenderSettings(Renderer& renderer);
    // Toon 材质自动描边：存在 Toon 材质时自动启用 Outline 并切延迟渲染，取消后恢复。
    void SyncToonOutline(Renderer& renderer);
    // 调试面板：调试视图、GPU Passes 与硬件能力诊断。
    void DrawDebug(Renderer& renderer);
    void DrawAssets(Renderer& renderer);
    void DrawConsole();
    void DrawStatusBar(Renderer& renderer, float fps, float frameMs);
    void BuildDefaultLayout(unsigned int dockspaceId);
    void ScanAssets(Renderer& renderer);
    void UndoTransform(Renderer& renderer);
    void RedoTransform(Renderer& renderer);
    // 场景结构变更（层级 / 可见性 / 增删）以整份实例快照进入撤销栈。
    void PushSceneUndo(Renderer& renderer, std::vector<Renderer::SceneObjectDesc> before);
    // 灯光增删 / 移动以灯光列表快照进入撤销栈。
    void PushLightUndo(Renderer& renderer, std::vector<Renderer::LightDesc> before);
    void DuplicateSelected(Renderer& renderer);
    void DeleteSelected(Renderer& renderer);
    // 多选：单选 / Ctrl 切换 / Shift 范围。
    void SelectOnly(int index);
    void ToggleSelected(int index);
    void SelectRange(int index, size_t count);
    void ClearSelection();
    bool IsSelected(int index) const;
    void LoadRecentScenes();
    void SaveRecentScenes();
    void AddRecentScene(const std::string& path);

    // Gizmo 拖拽前后快照，用于撤销 / 重做。
    struct TransformState {
        glm::vec3 position{0.0f};
        glm::vec3 rotation{0.0f};
        glm::vec3 scale{1.0f};
    };
    struct TransformUndo {
        int index = -1;
        TransformState before;
        TransformState after;
        // 为 true 时使用整份场景快照恢复，忽略上面的 TRS。
        bool sceneSnapshot = false;
        std::vector<Renderer::SceneObjectDesc> beforeScene;
        std::vector<Renderer::SceneObjectDesc> afterScene;
        // 为 true 时使用灯光列表快照恢复。
        bool lightSnapshot = false;
        std::vector<Renderer::LightDesc> beforeLights;
        std::vector<Renderer::LightDesc> afterLights;
    };

    static constexpr int kLightSelection = -2; // 方向光
    static constexpr int kLightIndexBase = -3; // 点光/聚光：kLightIndexBase - index
    static constexpr int kNoSelection = -1;

    // 点光/聚光索引与选择值互转。
    static int SelectionForLight(int index) { return kLightIndexBase - index; }
    static int LightIndexForSelection(int selection) {
        return selection <= kLightIndexBase ? kLightIndexBase - selection : -1;
    }

    bool m_buildDefaultLayout = true;
    bool m_initialFocus = true;
    bool m_showHierarchy = true;
    bool m_showInspector = true;
    bool m_showRenderSettings = true;
    bool m_showDebug = true;
    bool m_showViewport = true;
    bool m_showAssets = true;
    bool m_showConsole = true;
    bool m_showAbout = false;

    int m_selected = kNoSelection;
    // 多选对象索引（仅 >=0 的场景对象）；m_selected 保持为主选中项。
    std::vector<int> m_selection;
    int m_selectionAnchor = -1;
    bool m_viewportHovered = false;
    bool m_viewportFocused = false;
    int m_gizmoMode = 0; // 0 平移 / 1 旋转 / 2 缩放
    bool m_gizmoLocal = false;
    bool m_snapEnabled = false;
    float m_snapStep = 0.5f;
    bool m_gizmoWasUsing = false;
    int m_gizmoBeforeIndex = -1;
    TransformState m_gizmoBefore;
    // 灯光 Gizmo 拖拽前的状态。
    int m_gizmoBeforeLightIndex = -1;
    glm::vec3 m_gizmoBeforeLightPosition{0.0f};
    // 多选 Gizmo 组变换：拖拽开始时的世界矩阵与整份场景快照。
    bool m_gizmoGroup = false;
    glm::mat4 m_gizmoBeforePrimaryWorld{1.0f};
    std::vector<int> m_gizmoGroupIndices;
    std::vector<glm::mat4> m_gizmoGroupWorld;
    std::vector<Renderer::SceneObjectDesc> m_gizmoBeforeScene;
    std::vector<TransformUndo> m_undoStack;
    std::vector<TransformUndo> m_redoStack;

    // 视口显示选项。
    float m_viewportScale = 1.0f; // 0.5 / 0.75 / 1.0
    bool m_renderPaused = false;
    // Toon 自动描边：记录自动启用前用户的后处理/渲染模式设置。
    bool m_toonOutlineActive = false;
    bool m_toonSavedOutline = false;
    bool m_toonSavedDeferred = false;
    // 视口相机：-1 编辑相机，否则渲染指定场景摄像机。
    int m_viewCameraObject = -1;
    float m_viewportAspect = 16.0f / 9.0f;
    // 最近一帧编辑相机位姿，用于新建摄像机时初始化视角。
    glm::vec3 m_lastEditorCameraPosition{0.0f, 1.8f, 7.5f};
    float m_lastEditorCameraYaw = -90.0f;
    float m_lastEditorCameraPitch = -12.0f;
    char m_hierarchyFilter[128] = {};

    // 场景文件与自动保存。
    std::string m_scenePath = "scene.json";
    std::vector<std::string> m_recentScenes;
    bool m_autosaveEnabled = true;
    float m_autosaveTimer = 0.0f;
    bool m_openSceneModal = false;
    bool m_saveAsModal = false;
    char m_scenePathBuffer[512] = {};

    std::vector<AssetEntry> m_assets;
    std::vector<std::string> m_folders;
    int m_selectedAsset = -1;
    int m_selectedFolder = -1; // -1 表示全部
    bool m_assetsScanned = false;

    std::vector<LogEntry> m_logCache;
    uint64_t m_logVersion = 0;
    bool m_logAutoScroll = true;
};

} // namespace vke
