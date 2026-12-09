#define GLM_ENABLE_EXPERIMENTAL

#include "renderer/Renderer.h"

#include "core/Camera.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/euler_angles.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <algorithm>

namespace vke {

glm::mat4 Renderer::SceneObjectDesc::Transform() const {
    glm::mat4 matrix = glm::translate(glm::mat4(1.0f), transform.position);
    const glm::quat orientation = glm::yawPitchRoll(glm::radians(transform.rotation.y),
                                                    glm::radians(transform.rotation.x),
                                                    glm::radians(transform.rotation.z));
    matrix *= glm::mat4_cast(orientation);
    return glm::scale(matrix, transform.scale);
}

Renderer::CameraComponent* Renderer::SceneObjectDesc::GetCamera() {
    for (SceneComponent& component : components) {
        if (auto* camera = std::get_if<CameraComponent>(&component)) {
            return camera;
        }
    }
    return nullptr;
}

const Renderer::CameraComponent* Renderer::SceneObjectDesc::GetCamera() const {
    for (const SceneComponent& component : components) {
        if (const auto* camera = std::get_if<CameraComponent>(&component)) {
            return camera;
        }
    }
    return nullptr;
}

Renderer::SceneObjectDesc* Renderer::SceneObjectAt(size_t index) {
    if (index >= m_drawInstances.size()) {
        return nullptr;
    }
    return &m_drawInstances[index];
}

glm::mat4 Renderer::WorldTransform(size_t index) const {
    if (index >= m_drawInstances.size()) {
        return glm::mat4(1.0f);
    }

    glm::mat4 world = m_drawInstances[index].Transform();
    int parent = m_drawInstances[index].parent;
    // 防御环：最多上溯对象总数那么多层。
    size_t guard = 0;
    while (parent >= 0 && static_cast<size_t>(parent) < m_drawInstances.size() &&
           guard++ < m_drawInstances.size()) {
        world = m_drawInstances[static_cast<size_t>(parent)].Transform() * world;
        parent = m_drawInstances[static_cast<size_t>(parent)].parent;
    }
    return world;
}

glm::vec3 Renderer::EulerDegreesYXZ(const glm::quat& orientation) {
    const glm::quat q = glm::normalize(orientation);
    // 与 glm::yawPitchRoll / Transform() 的 Y*X*Z 顺序严格互逆；
    // glm::eulerAngles 采用其他旋转顺序，直接使用会让多轴旋转在写回时跑偏。
    const float sinPitch = std::clamp(2.0f * (q.w * q.x - q.y * q.z), -1.0f, 1.0f);
    const float pitch = std::asin(sinPitch);
    const float yaw = std::atan2(2.0f * (q.x * q.z + q.w * q.y),
                                 1.0f - 2.0f * (q.x * q.x + q.y * q.y));
    const float roll = std::atan2(2.0f * (q.x * q.y + q.w * q.z),
                                  1.0f - 2.0f * (q.x * q.x + q.z * q.z));
    return glm::degrees(glm::vec3(pitch, yaw, roll));
}

bool Renderer::SetWorldTransform(size_t index, const glm::mat4& world) {
    if (index >= m_drawInstances.size()) {
        return false;
    }

    SceneObjectDesc& object = m_drawInstances[index];
    glm::mat4 local = world;
    if (object.parent >= 0 && static_cast<size_t>(object.parent) < m_drawInstances.size()) {
        const glm::mat4 parentWorld = WorldTransform(static_cast<size_t>(object.parent));
        if (std::abs(glm::determinant(parentWorld)) <= 1.0e-8f) {
            return false;
        }
        local = glm::inverse(parentWorld) * world;
    }

    glm::vec3 scale(1.0f);
    glm::vec3 translation(0.0f);
    glm::vec3 skew(0.0f);
    glm::vec4 perspective(0.0f);
    glm::quat orientation(1.0f, 0.0f, 0.0f, 0.0f);
    if (!glm::decompose(local, scale, orientation, translation, skew, perspective)) {
        return false;
    }
    object.transform.position = translation;
    object.transform.rotation = EulerDegreesYXZ(orientation);
    object.transform.scale = scale;
    m_asDirty = true;    return true;
}

bool Renderer::SetParent(size_t index, int parent) {
    if (index >= m_drawInstances.size()) {
        return false;
    }
    if (parent < -1 || static_cast<size_t>(parent) >= m_drawInstances.size()) {
        return false;
    }
    if (parent == static_cast<int>(index)) {
        return false;
    }

    // 沿目标父级的祖先链上溯，若回到 index 说明会成环。
    int cursor = parent;
    size_t guard = 0;
    while (cursor >= 0 && guard++ < m_drawInstances.size()) {
        if (static_cast<size_t>(cursor) == index) {
            return false;
        }
        cursor = m_drawInstances[static_cast<size_t>(cursor)].parent;
    }
    if (cursor >= 0) {
        return false; // 既有链本身异常，拒绝挂接
    }

    m_drawInstances[index].parent = parent;
    m_asDirty = true;
    return true;
}

int Renderer::AddSceneObject() {
    if (m_meshes.empty() || m_materials.empty()) {
        return -1;
    }
    SceneObjectDesc object;
    object.name = "Object " + std::to_string(m_drawInstances.size() + 1);
    object.meshIndex = 0;
    object.materialIndex = 0;
    m_drawInstances.push_back(std::move(object));
    m_asDirty = true;
    return static_cast<int>(m_drawInstances.size() - 1);
}

int Renderer::AddEmptySceneObject(const std::string& name, int kind) {
    SceneObjectDesc object;
    object.name = name.empty() ? "空物体" : name;
    // kind == 2 表示摄像机：挂 Camera 组件，节点本身按无网格节点处理。
    object.kind = kind == 2 ? 1 : kind;
    if (kind == 2) {
        object.components.emplace_back(CameraComponent{});
    }
    // 同名节点追加序号，便于在层级里区分。
    const std::string base = object.name;
    uint32_t ordinal = 1;
    for (const SceneObjectDesc& existing : m_drawInstances) {
        if (existing.name == base) {
            ++ordinal;
        }
    }
    if (ordinal > 1) {
        object.name = base + " " + std::to_string(ordinal);
    }
    object.meshIndex = kInvalidMesh;
    object.materialIndex = 0;
    m_drawInstances.push_back(std::move(object));
    m_asDirty = true;
    return static_cast<int>(m_drawInstances.size() - 1);
}

int Renderer::AddDecalSceneObject(const std::string& name) {
    const int index = AddEmptySceneObject(name.empty() ? "贴花" : name, 1);
    if (index < 0) {
        return -1;
    }
    SceneObjectDesc& object = m_drawInstances[static_cast<size_t>(index)];
    object.decal = true;
    // 默认竖直朝下投影到地面：绕 X 轴 90°，局部 XY 对应世界 XZ。
    object.transform.rotation = glm::vec3(90.0f, 0.0f, 0.0f);
    object.transform.scale = glm::vec3(2.0f, 2.0f, 1.0f);
    m_asDirty = true;
    return index;
}

int Renderer::MainCameraIndex() const {
    for (size_t i = 0; i < m_drawInstances.size(); ++i) {
        const CameraComponent* camera = m_drawInstances[i].GetCamera();
        if (camera != nullptr && camera->isMain) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void Renderer::SetMainCamera(int index) {
    for (size_t i = 0; i < m_drawInstances.size(); ++i) {
        SceneObjectDesc& object = m_drawInstances[i];
        if (CameraComponent* camera = object.GetCamera()) {
            camera->isMain = static_cast<int>(i) == index;
        }
    }
}

Camera Renderer::BuildCameraForObject(int index, float aspect) const {
    Camera camera;
    if (index < 0 || static_cast<size_t>(index) >= m_drawInstances.size()) {
        return camera;
    }
    const SceneObjectDesc& object = m_drawInstances[static_cast<size_t>(index)];
    const CameraComponent* cameraComponent = object.GetCamera();
    if (cameraComponent == nullptr) {
        return camera;
    }

    // 节点朝向（局部 -Z 为前方）换算为相机 yaw / pitch。
    const glm::mat4 world = WorldTransform(static_cast<size_t>(index));
    glm::vec3 forward = glm::vec3(world * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f));
    const float lengthSq = glm::dot(forward, forward);
    forward = lengthSq > 1.0e-12f ? forward * glm::inversesqrt(lengthSq)
                                 : glm::vec3(0.0f, 0.0f, -1.0f);
    const float yaw = glm::degrees(std::atan2(forward.z, forward.x));
    const float pitch = glm::degrees(std::asin(std::clamp(forward.y, -1.0f, 1.0f)));

    camera.SetPose(glm::vec3(world[3]), yaw, pitch);
    camera.SetPerspective(cameraComponent->fov, aspect, cameraComponent->nearZ,
                          cameraComponent->farZ);
    return camera;
}

int Renderer::DuplicateSceneObject(size_t index) {
    if (index >= m_drawInstances.size()) {
        return -1;
    }
    SceneObjectDesc copy = m_drawInstances[index];
    copy.name += " Copy";
    // 主摄像机唯一，复制的摄像机不能同时是主相机。
    if (CameraComponent* camera = copy.GetCamera()) {
        camera->isMain = false;
    }
    m_drawInstances.push_back(std::move(copy));
    m_asDirty = true;
    return static_cast<int>(m_drawInstances.size() - 1);
}

bool Renderer::RemoveSceneObject(size_t index) {
    if (index >= m_drawInstances.size()) {
        return false;
    }

    // 先保存子对象的世界矩阵，删除后改挂父级时维持原地。
    std::vector<std::pair<size_t, glm::mat4>> childrenWorld;
    for (size_t i = 0; i < m_drawInstances.size(); ++i) {
        if (m_drawInstances[i].parent == static_cast<int>(index)) {
            childrenWorld.emplace_back(i, WorldTransform(i));
        }
    }

    const int removedParent = m_drawInstances[index].parent;
    for (SceneObjectDesc& object : m_drawInstances) {
        if (object.parent == static_cast<int>(index)) {
            object.parent = removedParent;
        }
    }
    m_drawInstances.erase(m_drawInstances.begin() + static_cast<std::ptrdiff_t>(index));
    for (SceneObjectDesc& object : m_drawInstances) {
        if (object.parent > static_cast<int>(index)) {
            --object.parent;
        }
    }

    // 索引前移后恢复子对象世界变换。
    for (const auto& [oldIndex, world] : childrenWorld) {
        const size_t newIndex = oldIndex > index ? oldIndex - 1 : oldIndex;
        if (newIndex < m_drawInstances.size()) {
            SetWorldTransform(newIndex, world);
        }
    }
    m_asDirty = true;
    return true;
}

void Renderer::RestoreSceneObjects(const std::vector<SceneObjectDesc>& objects) {
    m_drawInstances = objects;
    m_asDirty = true;
    for (size_t i = 0; i < m_drawInstances.size(); ++i) {
        SceneObjectDesc& object = m_drawInstances[i];
        if (object.parent < -1 || static_cast<size_t>(object.parent) >= m_drawInstances.size() ||
            object.parent == static_cast<int>(i)) {
            object.parent = -1;
        }
    }
    // 清除潜在环：父链长度不可能超过对象总数。
    for (size_t i = 0; i < m_drawInstances.size(); ++i) {
        size_t guard = 0;
        int cursor = m_drawInstances[i].parent;
        while (cursor >= 0 && guard++ <= m_drawInstances.size()) {
            cursor = m_drawInstances[static_cast<size_t>(cursor)].parent;
        }
        if (cursor >= 0) {
            m_drawInstances[i].parent = -1;
        }
    }
}

uint32_t Renderer::MeshTriangleCount(uint32_t meshIndex) const {
    if (meshIndex >= m_meshes.size()) {
        return 0;
    }
    return m_meshes[meshIndex].indexCount / 3;
}

float Renderer::MeshBoundsRadius(uint32_t meshIndex) const {
    if (meshIndex >= m_meshes.size()) {
        return 0.0f;
    }
    return m_meshes[meshIndex].boundsRadius;
}

glm::vec3 Renderer::MeshBoundsCenter(uint32_t meshIndex) const {
    if (meshIndex >= m_meshes.size()) {
        return glm::vec3(0.0f);
    }
    return m_meshes[meshIndex].boundsCenter;
}

glm::vec3 Renderer::MeshBoundsMin(uint32_t meshIndex) const {
    if (meshIndex >= m_meshes.size()) {
        return glm::vec3(0.0f);
    }
    return m_meshes[meshIndex].boundsMin;
}

glm::vec3 Renderer::MeshBoundsMax(uint32_t meshIndex) const {
    if (meshIndex >= m_meshes.size()) {
        return glm::vec3(0.0f);
    }
    return m_meshes[meshIndex].boundsMax;
}

MaterialDesc Renderer::GetMaterial(size_t index) const {
    if (index >= m_materials.size()) {
        return MaterialDesc{};
    }
    return m_materials[index].params;
}

void Renderer::SetMaterial(size_t index, const MaterialDesc& material) {
    if (index >= m_materials.size()) {
        return;
    }
    GpuMaterial& gpuMaterial = m_materials[index];
    gpuMaterial.params = material;
    gpuMaterial.alphaMode = material.alphaMode;
    gpuMaterial.doubleSided = material.doubleSided;
    UpdateMaterialUniform(index);
}


void Renderer::SetViewportExtent(uint32_t width, uint32_t height) {
    const uint32_t clampedWidth = std::max(16u, width);
    const uint32_t clampedHeight = std::max(16u, height);
    m_pendingViewportExtent = {clampedWidth, clampedHeight};
    // 只标记待重建，真正的 m_viewportExtent 在资源重建成功后才会切换。
    if (clampedWidth != m_viewportExtent.width || clampedHeight != m_viewportExtent.height) {
        m_viewportDirty = true;
    }
}

} // namespace vke
