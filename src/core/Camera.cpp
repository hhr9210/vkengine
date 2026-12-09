#include "core/Camera.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace vke {

void Camera::SetPerspective(float fovYDegrees, float aspect, float nearZ, float farZ) {
    m_fovYDegrees = fovYDegrees;
    m_aspect = aspect;
    m_near = nearZ;
    m_far = farZ;
}

void Camera::SetAspect(float aspect) {
    if (aspect > 0.0f) {
        m_aspect = aspect;
    }
}

void Camera::SetPose(const glm::vec3& position, float yawDegrees, float pitchDegrees) {
    m_position = position;
    m_yawDegrees = yawDegrees;
    m_pitchDegrees = std::clamp(pitchDegrees, -89.0f, 89.0f);
}

float Camera::FovYRadians() const {
    return glm::radians(m_fovYDegrees);
}

glm::vec3 Camera::Forward() const {
    const float yaw = glm::radians(m_yawDegrees);
    const float pitch = glm::radians(m_pitchDegrees);
    return glm::normalize(glm::vec3(std::cos(pitch) * std::cos(yaw),
                                    std::sin(pitch),
                                    std::cos(pitch) * std::sin(yaw)));
}

void Camera::Rotate(float deltaYawDegrees, float deltaPitchDegrees) {
    m_yawDegrees += deltaYawDegrees;
    m_pitchDegrees = std::clamp(m_pitchDegrees + deltaPitchDegrees, -89.0f, 89.0f);
}

void Camera::Orbit(float deltaYawDegrees, float deltaPitchDegrees, float distance) {
    const glm::vec3 pivot = m_position + Forward() * distance;
    Rotate(deltaYawDegrees, deltaPitchDegrees);
    m_position = pivot - Forward() * distance;
}

void Camera::Dolly(float amount) {
    m_position += Forward() * amount;
}

void Camera::MoveLocal(float right, float up, float forward, float deltaSeconds, float speed) {
    const float yaw = glm::radians(m_yawDegrees);
    const glm::vec3 forwardDir(std::cos(yaw), 0.0f, std::sin(yaw));
    const glm::vec3 rightDir(-std::sin(yaw), 0.0f, std::cos(yaw));
    const glm::vec3 upDir(0.0f, 1.0f, 0.0f);

    const glm::vec3 direction = forwardDir * forward + rightDir * right + upDir * up;
    m_position += direction * (speed * deltaSeconds);
}

glm::mat4 Camera::View() const {
    return glm::lookAt(m_position, m_position + Forward(), glm::vec3(0.0f, 1.0f, 0.0f));
}

glm::mat4 Camera::Projection() const {
    // RH_ZO：右手坐标系，深度范围 [0,1]，符合 Vulkan 约定。
    glm::mat4 projection = glm::perspectiveRH_ZO(glm::radians(m_fovYDegrees), m_aspect, m_near, m_far);
    // Vulkan NDC 的 Y 轴向下，翻转投影以保持画面正向。
    projection[1][1] *= -1.0f;
    return projection;
}

glm::mat4 Camera::ViewProjection() const {
    return Projection() * View();
}

} // namespace vke
