#include "renderer/Renderer.h"

#include "core/Camera.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace vke {
namespace {

// Halton 低差异序列：用于 TAA 亚像素抖动，避免采样点聚集。
// Halton 低差异序列：用于 TAA 亚像素抖动，避免采样点聚集。
float Halton(uint32_t index, uint32_t base) {
    float result = 0.0f;
    float fraction = 1.0f;
    while (index > 0) {
        fraction /= static_cast<float>(base);
        result += fraction * static_cast<float>(index % base);
        index /= base;
    }
    return result;
}

} // namespace

// 每帧场景 UBO 与 Clustered 光照数据写入。
void Renderer::UpdateSceneUniform(uint32_t frameIndex, const Camera& camera) {
    SceneUniform uniform{};
    uniform.viewProjection = camera.ViewProjection();
    // TAA：对投影矩阵施加亚像素抖动，让历史帧采样覆盖不同的像素中心。
    if (m_settings.aaMode == 2 && m_viewportExtent.width > 0 && m_viewportExtent.height > 0) {
        const uint32_t sampleIndex = m_postChain.res.aaJitterIndex + 1;
        const float jitterX = (Halton(sampleIndex, 2) - 0.5f) * 2.0f /
                              static_cast<float>(m_viewportExtent.width);
        const float jitterY = (Halton(sampleIndex, 3) - 0.5f) * 2.0f /
                              static_cast<float>(m_viewportExtent.height);
        uniform.viewProjection[2][0] += jitterX;
        uniform.viewProjection[2][1] += jitterY;
    }
    ++m_postChain.res.aaJitterIndex;
    uniform.inverseViewProjection = glm::inverse(uniform.viewProjection);
    // TAA 重投影：保存上一帧实际使用的视图投影矩阵。
    uniform.prevViewProjection = m_postChain.res.prevViewProjection;

    const glm::vec3 lightDirection = glm::normalize(m_settings.lightDirection);

    // 级联划分：对数与线性混合（practical split scheme）
    const float nearZ = camera.NearZ();
    const float shadowFar =
        std::min(camera.FarZ(), std::max(m_settings.shadowDistance, 10.0f));
    const float lambda = 0.55f;
    float splits[kCascadeCount]{};
    for (uint32_t i = 0; i < kCascadeCount; ++i) {
        const float p = static_cast<float>(i + 1) / static_cast<float>(kCascadeCount);
        const float logSplit = nearZ * std::pow(shadowFar / nearZ, p);
        const float uniformSplit = nearZ + (shadowFar - nearZ) * p;
        splits[i] = lambda * logSplit + (1.0f - lambda) * uniformSplit;
    }

    const glm::mat4 inverseView = glm::inverse(camera.View());
    const glm::vec3 cameraPos = glm::vec3(inverseView[3]);
    const glm::vec3 cameraRight = glm::normalize(glm::vec3(inverseView[0]));
    const glm::vec3 cameraUp = glm::normalize(glm::vec3(inverseView[1]));
    const glm::vec3 cameraForward = -glm::normalize(glm::vec3(inverseView[2]));
    const float tanHalfFov = std::tan(camera.FovYRadians() * 0.5f);
    const glm::vec3 lightUp = std::fabs(lightDirection.y) > 0.99f ? glm::vec3(0.0f, 0.0f, 1.0f)
                                                                  : glm::vec3(0.0f, 1.0f, 0.0f);

    float cascadeNear = nearZ;
    for (uint32_t cascade = 0; cascade < kCascadeCount; ++cascade) {
        const float cascadeFar = splits[cascade];

        glm::vec3 corners[8];
        int index = 0;
        for (int z = 0; z < 2; ++z) {
            const float distance = (z == 0) ? cascadeNear : cascadeFar;
            for (int y = -1; y <= 1; y += 2) {
                for (int x = -1; x <= 1; x += 2) {
                    corners[index++] = cameraPos + cameraForward * distance +
                                       cameraRight * (static_cast<float>(x) * tanHalfFov * camera.Aspect() * distance) +
                                       cameraUp * (static_cast<float>(y) * tanHalfFov * distance);
                }
            }
        }

        glm::vec3 center(0.0f);
        for (const glm::vec3& corner : corners) {
            center += corner;
        }
        center /= 8.0f;

        float radius = 0.0f;
        for (const glm::vec3& corner : corners) {
            radius = std::max(radius, glm::length(corner - center));
        }
        radius = std::max(radius, 1.0f);

        // 用包围球构造稳定的正交投影，并对光源空间中心做纹素对齐以抑制抖动
        const glm::vec3 eye = center - lightDirection * (radius * 3.0f);
        const glm::mat4 lightView = glm::lookAt(eye, center, lightUp);
        glm::mat4 lightProjection = glm::orthoRH_ZO(-radius, radius, -radius, radius,
                                                    0.01f, radius * 6.0f);

        const float texelSize = (2.0f * radius) / static_cast<float>(kShadowSize);
        const glm::vec4 centerLight = lightView * glm::vec4(center, 1.0f);
        const float snapX = std::round(centerLight.x / texelSize) * texelSize - centerLight.x;
        const float snapY = std::round(centerLight.y / texelSize) * texelSize - centerLight.y;
        lightProjection[3][0] += lightProjection[0][0] * snapX;
        lightProjection[3][1] += lightProjection[1][1] * snapY;

        uniform.lightViewProjection[cascade] = lightProjection * lightView;
        m_shadowPass.res.lightViewProjection[cascade] = uniform.lightViewProjection[cascade];
        cascadeNear = cascadeFar;
    }

    uniform.cascadeSplits = glm::vec4(splits[0], splits[1], splits[2],
                                      std::max(0.05f, m_settings.shadowSoftness * m_settings.shadowLightSize));
    uniform.cameraPosition = glm::vec4(camera.Position(), 1.0f);
    uniform.lightDirection =
        glm::vec4(lightDirection, m_settings.sunEnabled ? m_settings.lightIntensity : 0.0f);
    uniform.lightColor = glm::vec4(m_settings.lightColor, 1.0f);
    uniform.params = glm::vec4(m_settings.iblIntensity, m_settings.shadows ? 1.0f : 0.0f,
                               static_cast<float>(m_settings.debugMode), m_prefilterMaxLod);

    uniform.view = camera.View();
    uniform.clusterParams =
        glm::vec4(nearZ, camera.FarZ(), tanHalfFov, camera.Aspect());
    // NPR 卡通色阶数（至少 1 档）。
    uniform.nprParams = glm::vec4(static_cast<float>(std::max(m_settings.toonBands, 1)), 0.0f,
                                  0.0f, 0.0f);
    // 平面反射：x 为镜面高度（主通道取极小值，禁用镜像裁剪），
    // y 为反射强度，z/w 为视口尺寸（着色器用它把 gl_FragCoord 转成采样 UV）。
    uniform.reflectionParams = glm::vec4(
        -1.0e9f, m_settings.planarReflection ? m_settings.planarReflectionIntensity : 0.0f,
        static_cast<float>(m_viewportExtent.width), static_cast<float>(m_viewportExtent.height));

    m_postChain.res.prevViewProjection = uniform.viewProjection;
    std::memcpy(m_sceneUniformMapped[frameIndex], &uniform, sizeof(uniform));

    // 镜像相机 UBO：复制定向光/阴影/聚簇等全部光照数据，只替换与相机相关部分。
    if (frameIndex < m_reflectionUniformMapped.size() &&
        m_reflectionUniformMapped[frameIndex] != nullptr) {
        SceneUniform reflection = uniform;
        const float planeY = m_settings.planarReflectionPlaneY;
        // 关于水平面 y = planeY 的镜像矩阵：y' = 2 * planeY - y。
        glm::mat4 mirror(1.0f);
        mirror[1][1] = -1.0f;
        mirror[3][1] = 2.0f * planeY;
        const glm::mat4 view = camera.View();
        // 主投影矩阵 = 视图投影 * 视图逆矩阵（避免额外保存投影矩阵）。
        const glm::mat4 projection = uniform.viewProjection * glm::inverse(view);
        const glm::mat4 reflectedView = view * mirror;
        const glm::mat4 reflectedViewProjection = projection * reflectedView;
        reflection.viewProjection = reflectedViewProjection;
        reflection.inverseViewProjection = glm::inverse(reflectedViewProjection);
        reflection.cameraPosition = mirror * glm::vec4(camera.Position(), 1.0f);
        // 反射通道内 x 为裁剪平面高度（丢弃镜面以下的片元），y = 0 表示不再采样反射。
        reflection.reflectionParams = glm::vec4(planeY, 0.0f,
                                                static_cast<float>(m_viewportExtent.width),
                                                static_cast<float>(m_viewportExtent.height));
        std::memcpy(m_reflectionUniformMapped[frameIndex], &reflection, sizeof(reflection));
    }
    UpdateClusterData(frameIndex, camera);
}

void Renderer::UpdateClusterData(uint32_t frameIndex, const Camera& camera) {
    if (frameIndex >= m_lightMapped.size() || m_lightMapped[frameIndex] == nullptr ||
        m_clusterCountMapped[frameIndex] == nullptr || m_clusterIndexMapped[frameIndex] == nullptr) {
        return;
    }

    auto* gpuLights = static_cast<GpuLight*>(m_lightMapped[frameIndex]);
    const uint32_t lightCount =
        std::min(static_cast<uint32_t>(m_lights.size()), static_cast<uint32_t>(kMaxLights));
    const bool shadowCasting = m_settings.shadows && m_settings.lightShadows;
    auto* shadowMatrices =
        (frameIndex < m_shadowPass.res.lightShadowMatrixMapped.size() && m_shadowPass.res.lightShadowMatrixMapped[frameIndex] != nullptr)
            ? static_cast<glm::mat4*>(m_shadowPass.res.lightShadowMatrixMapped[frameIndex])
            : nullptr;
    uint32_t spotShadowCount = 0;
    uint32_t pointShadowCount = 0;
    static const glm::vec3 kFaceDirs[6] = {{1.0f, 0.0f, 0.0f},  {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f},
                                           {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},  {0.0f, 0.0f, -1.0f}};
    static const glm::vec3 kFaceUps[6] = {{0.0f, -1.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                                          {0.0f, 0.0f, 1.0f},  {0.0f, -1.0f, 0.0f}, {0.0f, -1.0f, 0.0f}};
    for (uint32_t i = 0; i < lightCount; ++i) {
        const LightDesc& light = m_lights[i];
        const float outerCos =
            std::cos(glm::radians(std::clamp(light.outerConeDeg, 0.0f, 89.0f)));
        const float innerCos =
            std::cos(glm::radians(std::clamp(light.innerConeDeg, 0.0f, 89.0f)));
        const glm::vec3 direction =
            glm::length(light.direction) > 1e-5f ? glm::normalize(light.direction)
                                                 : glm::vec3(0.0f, -1.0f, 0.0f);
        gpuLights[i].positionRange = glm::vec4(light.position, std::max(light.range, 0.01f));
        gpuLights[i].colorIntensity =
            light.enabled
                ? glm::vec4(light.color * std::max(light.intensity, 0.0f),
                            light.type == 2 ? 2.0f : 1.0f)
                : glm::vec4(0.0f, 0.0f, 0.0f, light.type == 2 ? 2.0f : 1.0f);
        gpuLights[i].directionCos = glm::vec4(direction, outerCos);

        // 分配阴影层：聚光 1 层，点光 6 层；超出上限或已禁用的光源不投影。
        int shadowLayer = -1;
        int shadowFaces = 0;
        if (shadowCasting && light.enabled) {
            if (light.type == 2 && spotShadowCount < kMaxShadowSpotLights) {
                shadowLayer = static_cast<int>(spotShadowCount);
                shadowFaces = 1;
                ++spotShadowCount;
            } else if (light.type == 1 && pointShadowCount < kMaxShadowPointLights) {
                shadowLayer = static_cast<int>(kMaxShadowSpotLights + pointShadowCount * 6);
                shadowFaces = 6;
                ++pointShadowCount;
            }
        }
        gpuLights[i].params = glm::vec4(innerCos, static_cast<float>(shadowLayer),
                                        static_cast<float>(shadowFaces), 0.0f);

        if (shadowLayer >= 0 && shadowMatrices != nullptr) {
            const float range = std::max(light.range, 0.1f);
            if (light.type == 2) {
                // 聚光：透视投影，视锥略大于外锥以覆盖软阴影。
                const float fov = glm::radians(std::min(light.outerConeDeg * 2.0f + 4.0f, 170.0f));
                const glm::mat4 projection = glm::perspectiveRH_ZO(fov, 1.0f, 0.05f, range);
                const glm::vec3 up = std::fabs(direction.y) > 0.99f ? glm::vec3(0.0f, 0.0f, 1.0f)
                                                                    : glm::vec3(0.0f, 1.0f, 0.0f);
                const glm::mat4 view = glm::lookAt(light.position, light.position + direction, up);
                shadowMatrices[shadowLayer * 6] = projection * view;
            } else {
                // 点光：6 个 90° 面，面顺序与片段着色器保持一致。
                const glm::mat4 projection =
                    glm::perspectiveRH_ZO(glm::radians(90.0f), 1.0f, 0.05f, range);
                for (int face = 0; face < 6; ++face) {
                    const glm::mat4 view =
                        glm::lookAt(light.position, light.position + kFaceDirs[face], kFaceUps[face]);
                    shadowMatrices[shadowLayer * 6 + face] = projection * view;
                }
            }
        }
    }

    // GPU 聚簇开启时由 cluster.comp 写簇计数与索引，CPU 不再做 O(光源×簇) 遍历。
    if (m_settings.gpuClusterAssignment && m_clusterPipeline != VK_NULL_HANDLE) {
        return;
    }

    auto* counts = static_cast<uint32_t*>(m_clusterCountMapped[frameIndex]);
    auto* indices = static_cast<uint32_t*>(m_clusterIndexMapped[frameIndex]);
    std::fill(counts, counts + kClusterCount, 0u);

    const float nearZ = camera.NearZ();
    const float farZ = camera.FarZ();
    const float tanHalfFov = std::tan(camera.FovYRadians() * 0.5f);
    const float aspect = camera.Aspect();
    const glm::mat4 view = camera.View();
    const float logRange = std::log(farZ / nearZ);

    // 预计算每个簇在视图空间中的保守 AABB（x/y 取远平面边界以覆盖整段）。
    struct ClusterAabb {
        glm::vec3 min;
        glm::vec3 max;
    };
    std::vector<ClusterAabb> aabbs(kClusterCount);
    for (uint32_t iz = 0; iz < kClusterZ; ++iz) {
        const float zNear = nearZ * std::exp(logRange * static_cast<float>(iz) / kClusterZ);
        const float zFar = nearZ * std::exp(logRange * static_cast<float>(iz + 1) / kClusterZ);
        const float halfHeight = zFar * tanHalfFov;
        const float halfWidth = halfHeight * aspect;
        for (uint32_t iy = 0; iy < kClusterY; ++iy) {
            const float y0 = -halfHeight + 2.0f * halfHeight * static_cast<float>(iy) / kClusterY;
            const float y1 =
                -halfHeight + 2.0f * halfHeight * static_cast<float>(iy + 1) / kClusterY;
            for (uint32_t ix = 0; ix < kClusterX; ++ix) {
                const float x0 = -halfWidth + 2.0f * halfWidth * static_cast<float>(ix) / kClusterX;
                const float x1 =
                    -halfWidth + 2.0f * halfWidth * static_cast<float>(ix + 1) / kClusterX;
                const uint32_t cluster = (iz * kClusterY + iy) * kClusterX + ix;
                aabbs[cluster].min = glm::vec3(x0, y0, -zFar);
                aabbs[cluster].max = glm::vec3(x1, y1, -zNear);
            }
        }
    }

    for (uint32_t lightIndex = 0; lightIndex < lightCount; ++lightIndex) {
        const LightDesc& light = m_lights[lightIndex];
        const glm::vec4 viewCenter = view * glm::vec4(light.position, 1.0f);
        const glm::vec3 center(viewCenter);
        const float radius = std::max(light.range, 0.01f);
        const float radiusSquared = radius * radius;
        for (uint32_t cluster = 0; cluster < kClusterCount; ++cluster) {
            const glm::vec3 closest = glm::clamp(center, aabbs[cluster].min, aabbs[cluster].max);
            const glm::vec3 delta = center - closest;
            if (glm::dot(delta, delta) > radiusSquared) {
                continue;
            }
            uint32_t& count = counts[cluster];
            if (count < kMaxLightsPerCluster) {
                indices[cluster * kMaxLightsPerCluster + count] = lightIndex;
                ++count;
            }
        }
    }

}

} // namespace vke
