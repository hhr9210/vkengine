#pragma once

#include <glm/glm.hpp>

namespace vke {

// 自由视角相机：yaw/pitch 朝向 + 透视投影，适配 Vulkan 的 [0,1] 深度与 Y 向下 NDC。
class Camera {
public:
    void SetPerspective(float fovYDegrees, float aspect, float nearZ, float farZ);
    void SetAspect(float aspect);
    void SetPosition(const glm::vec3& position) { m_position = position; }
    // 直接设置位置与朝向（度），用于从场景摄像机节点构建渲染相机。
    void SetPose(const glm::vec3& position, float yawDegrees, float pitchDegrees);
    float YawDegrees() const { return m_yawDegrees; }
    float PitchDegrees() const { return m_pitchDegrees; }
    // 保持当前朝向，把相机移动到以 target 为焦点、distance 为距离的位置。
    void FocusOn(const glm::vec3& target, float distance) {
        m_position = target - Forward() * distance;
    }

    // 鼠标增量（度）旋转视角。
    void Rotate(float deltaYawDegrees, float deltaPitchDegrees);
    // 以相机前方 distance 处的点为轴心环绕旋转。
    void Orbit(float deltaYawDegrees, float deltaPitchDegrees, float distance);
    // 沿视线方向前后移动（滚轮缩放用）。
    void Dolly(float amount);
    // 按相机自身朝向移动：right/up/forward 取 -1/0/1。
    void MoveLocal(float right, float up, float forward, float deltaSeconds, float speed);

    const glm::vec3& Position() const { return m_position; }
    float FovYRadians() const;
    float Aspect() const { return m_aspect; }
    float NearZ() const { return m_near; }
    float FarZ() const { return m_far; }
    glm::vec3 Forward() const;
    glm::mat4 View() const;
    glm::mat4 Projection() const;
    glm::mat4 ViewProjection() const;

private:
    glm::vec3 m_position{0.0f, 1.8f, 7.5f};
    float m_yawDegrees = -90.0f;
    float m_pitchDegrees = -12.0f;
    float m_fovYDegrees = 60.0f;
    float m_aspect = 16.0f / 9.0f;
    float m_near = 0.1f;
    float m_far = 100.0f;
};

} // namespace vke
