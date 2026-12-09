#include "renderer/ibl/IblGenerator.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace vke {
namespace {

constexpr float kPi = 3.14159265359f;

uint16_t ToHalf(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t sign = (bits >> 16u) & 0x8000u;
    const int32_t exponent = static_cast<int32_t>((bits >> 23u) & 0xffu) - 127;
    const uint32_t mantissa = bits & 0x7fffffu;
    if (exponent <= -15) {
        return static_cast<uint16_t>(sign);
    }
    if (exponent >= 16) {
        return static_cast<uint16_t>(sign | 0x7c00u);
    }
    return static_cast<uint16_t>(sign | static_cast<uint32_t>(exponent + 15) << 10u |
                                 (mantissa >> 13u));
}

// 与 sky.frag 一致的天空渐变（不含太阳盘，避免光照方向改变后 IBL 失效）。
glm::vec3 SkyRadiance(const glm::vec3& direction) {
    const float t = glm::clamp(direction.y * 0.5f + 0.5f, 0.0f, 1.0f);
    const glm::vec3 horizon(0.60f, 0.70f, 0.82f);
    const glm::vec3 zenith(0.16f, 0.32f, 0.62f);
    return glm::mix(horizon, zenith, std::pow(t, 0.8f));
}

// 标准立方体贴图面方向约定（与 Vulkan/GL 采样一致）。
glm::vec3 CubeDirection(uint32_t face, float u, float v) {
    glm::vec3 direction;
    switch (face) {
        case 0: direction = glm::vec3(1.0f, -v, -u); break;
        case 1: direction = glm::vec3(-1.0f, -v, u); break;
        case 2: direction = glm::vec3(u, 1.0f, v); break;
        case 3: direction = glm::vec3(u, -1.0f, -v); break;
        case 4: direction = glm::vec3(u, -v, 1.0f); break;
        default: direction = glm::vec3(-u, -v, -1.0f); break;
    }
    return glm::normalize(direction);
}

glm::vec2 Hammersley(uint32_t index, uint32_t count) {
    uint32_t bits = index;
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return glm::vec2(static_cast<float>(index) / static_cast<float>(count),
                     static_cast<float>(bits) * 2.3283064365386963e-10f);
}

void BuildBasis(const glm::vec3& normal, glm::vec3& tangent, glm::vec3& bitangent) {
    const glm::vec3 up = std::fabs(normal.z) < 0.999f ? glm::vec3(0.0f, 0.0f, 1.0f)
                                                      : glm::vec3(1.0f, 0.0f, 0.0f);
    tangent = glm::normalize(glm::cross(up, normal));
    bitangent = glm::cross(normal, tangent);
}

glm::vec3 ImportanceSampleGGX(const glm::vec2& xi, const glm::vec3& normal, float roughness) {
    const float a = roughness * roughness;
    const float phi = 2.0f * kPi * xi.x;
    const float cosTheta = std::sqrt((1.0f - xi.y) / (1.0f + (a * a - 1.0f) * xi.y));
    const float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));

    const glm::vec3 local(std::cos(phi) * sinTheta, std::sin(phi) * sinTheta, cosTheta);
    glm::vec3 tangent;
    glm::vec3 bitangent;
    BuildBasis(normal, tangent, bitangent);
    return glm::normalize(tangent * local.x + bitangent * local.y + normal * local.z);
}

glm::vec3 CosineSampleHemisphere(const glm::vec2& xi, const glm::vec3& normal) {
    const float phi = 2.0f * kPi * xi.x;
    const float cosTheta = std::sqrt(1.0f - xi.y);
    const float sinTheta = std::sqrt(xi.y);

    const glm::vec3 local(std::cos(phi) * sinTheta, std::sin(phi) * sinTheta, cosTheta);
    glm::vec3 tangent;
    glm::vec3 bitangent;
    BuildBasis(normal, tangent, bitangent);
    return glm::normalize(tangent * local.x + bitangent * local.y + normal * local.z);
}

float GeometrySchlickGGX(float NdotV, float roughness) {
    const float k = (roughness * roughness) / 2.0f;
    return NdotV / (NdotV * (1.0f - k) + k);
}

float GeometrySmith(float NdotV, float NdotL, float roughness) {
    return GeometrySchlickGGX(NdotV, roughness) * GeometrySchlickGGX(NdotL, roughness);
}

void WriteRGBA(std::vector<uint16_t>& buffer, size_t offset, const glm::vec3& color) {
    buffer[offset + 0] = ToHalf(color.r);
    buffer[offset + 1] = ToHalf(color.g);
    buffer[offset + 2] = ToHalf(color.b);
    buffer[offset + 3] = ToHalf(1.0f);
}

// 等距柱状环境图采样器：方向 → 经纬度 UV，双线性插值。
struct EnvironmentSampler {
    const float* data = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;

    glm::vec3 Fetch(int x, int y) const {
        const int w = static_cast<int>(width);
        x = ((x % w) + w) % w;
        y = std::max(0, std::min(y, static_cast<int>(height) - 1));
        const size_t index = (static_cast<size_t>(y) * width + static_cast<size_t>(x)) * 3;
        return glm::vec3(data[index], data[index + 1], data[index + 2]);
    }

    glm::vec3 Sample(const glm::vec3& direction) const {
        const glm::vec3 dir = glm::normalize(direction);
        const float u = std::atan2(dir.z, dir.x) / (2.0f * kPi) + 0.5f;
        const float v = std::acos(std::max(-1.0f, std::min(1.0f, dir.y))) / kPi;
        const float fx = u * static_cast<float>(width) - 0.5f;
        const float fy = v * static_cast<float>(height) - 0.5f;
        const int x0 = static_cast<int>(std::floor(fx));
        const int y0 = static_cast<int>(std::floor(fy));
        const float tx = fx - static_cast<float>(x0);
        const float ty = fy - static_cast<float>(y0);
        const glm::vec3 c00 = Fetch(x0, y0);
        const glm::vec3 c10 = Fetch(x0 + 1, y0);
        const glm::vec3 c01 = Fetch(x0, y0 + 1);
        const glm::vec3 c11 = Fetch(x0 + 1, y0 + 1);
        return glm::mix(glm::mix(c00, c10, tx), glm::mix(c01, c11, tx), ty);
    }
};

} // namespace

IblData GenerateIblData(uint32_t irradianceSize, uint32_t prefilterSize, uint32_t brdfSize) {
    IblData data;

    // 漫反射辐照度：余弦加权采样，结果是平均辐亮度（已含 1/PI）。
    data.irradianceSize = irradianceSize;
    data.irradianceRGBA.assign(static_cast<size_t>(irradianceSize) * irradianceSize * 6 * 4, 0);
    constexpr uint32_t kIrradianceSamples = 256;
    for (uint32_t face = 0; face < 6; ++face) {
        for (uint32_t y = 0; y < irradianceSize; ++y) {
            for (uint32_t x = 0; x < irradianceSize; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(irradianceSize) * 2.0f - 1.0f;
                const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(irradianceSize) * 2.0f - 1.0f;
                const glm::vec3 normal = CubeDirection(face, u, v);

                glm::vec3 sum(0.0f);
                for (uint32_t i = 0; i < kIrradianceSamples; ++i) {
                    sum += SkyRadiance(CosineSampleHemisphere(Hammersley(i, kIrradianceSamples), normal));
                }
                const glm::vec3 color = sum / static_cast<float>(kIrradianceSamples);
                const size_t offset =
                    ((static_cast<size_t>(face) * irradianceSize + y) * irradianceSize + x) * 4;
                WriteRGBA(data.irradianceRGBA, offset, color);
            }
        }
    }

    // 镜面预过滤：GGX 重要性采样，逐 mip 对应不同粗糙度。
    data.prefilterSize = prefilterSize;
    uint32_t mipLevels = 1;
    for (uint32_t size = prefilterSize; size > 1; size >>= 1) {
        ++mipLevels;
    }
    mipLevels = std::max(mipLevels, 1u);
    data.prefilterMipLevels = mipLevels;
    data.prefilterMipsRGBA.resize(mipLevels);

    constexpr uint32_t kPrefilterSamples = 64;
    for (uint32_t mip = 0; mip < mipLevels; ++mip) {
        const uint32_t size = std::max(1u, prefilterSize >> mip);
        const float roughness =
            mipLevels > 1 ? static_cast<float>(mip) / static_cast<float>(mipLevels - 1) : 0.0f;
        std::vector<uint16_t>& mipData = data.prefilterMipsRGBA[mip];
        mipData.assign(static_cast<size_t>(size) * size * 6 * 4, 0);

        for (uint32_t face = 0; face < 6; ++face) {
            for (uint32_t y = 0; y < size; ++y) {
                for (uint32_t x = 0; x < size; ++x) {
                    const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(size) * 2.0f - 1.0f;
                    const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(size) * 2.0f - 1.0f;
                    const glm::vec3 normal = CubeDirection(face, u, v);
                    const glm::vec3 view = normal;

                    glm::vec3 sum(0.0f);
                    float weight = 0.0f;
                    for (uint32_t i = 0; i < kPrefilterSamples; ++i) {
                        const glm::vec3 halfway =
                            ImportanceSampleGGX(Hammersley(i, kPrefilterSamples), normal, roughness);
                        const glm::vec3 light =
                            glm::normalize(2.0f * glm::dot(view, halfway) * halfway - view);
                        const float NdotL = std::max(glm::dot(normal, light), 0.0f);
                        if (NdotL > 0.0f) {
                            sum += SkyRadiance(light) * NdotL;
                            weight += NdotL;
                        }
                    }
                    const glm::vec3 color = weight > 0.0f ? sum / weight : SkyRadiance(normal);
                    const size_t offset = ((static_cast<size_t>(face) * size + y) * size + x) * 4;
                    WriteRGBA(mipData, offset, color);
                }
            }
        }
    }

    // BRDF 积分 LUT（split-sum 的第二项）。
    data.brdfSize = brdfSize;
    data.brdfRG.assign(static_cast<size_t>(brdfSize) * brdfSize * 2, 0);
    constexpr uint32_t kBrdfSamples = 128;
    for (uint32_t y = 0; y < brdfSize; ++y) {
        for (uint32_t x = 0; x < brdfSize; ++x) {
            const float NdotV = (static_cast<float>(x) + 0.5f) / static_cast<float>(brdfSize);
            const float roughness = (static_cast<float>(y) + 0.5f) / static_cast<float>(brdfSize);
            const glm::vec3 view(std::sqrt(std::max(0.0f, 1.0f - NdotV * NdotV)), 0.0f, NdotV);

            float scale = 0.0f;
            float bias = 0.0f;
            for (uint32_t i = 0; i < kBrdfSamples; ++i) {
                const glm::vec3 halfway =
                    ImportanceSampleGGX(Hammersley(i, kBrdfSamples), glm::vec3(0.0f, 0.0f, 1.0f), roughness);
                const glm::vec3 light =
                    glm::normalize(2.0f * glm::dot(view, halfway) * halfway - view);
                const float NdotL = std::max(light.z, 0.0f);
                const float NdotH = std::max(halfway.z, 0.0f);
                const float VdotH = std::max(glm::dot(view, halfway), 0.0f);
                if (NdotL > 0.0f) {
                    const float geometry = GeometrySmith(NdotV, NdotL, roughness);
                    const float visibility = (geometry * VdotH) / std::max(NdotH * NdotV, 1e-6f);
                    const float fresnel = std::pow(1.0f - VdotH, 5.0f);
                    scale += (1.0f - fresnel) * visibility;
                    bias += fresnel * visibility;
                }
            }
            const size_t offset = (static_cast<size_t>(y) * brdfSize + x) * 2;
            data.brdfRG[offset + 0] = ToHalf(scale / static_cast<float>(kBrdfSamples));
            data.brdfRG[offset + 1] = ToHalf(bias / static_cast<float>(kBrdfSamples));
        }
    }

    return data;
}

void GenerateEnvironmentIbl(const float* equirectRGB, uint32_t width, uint32_t height, IblData& out,
                            uint32_t irradianceSize, uint32_t prefilterSize) {
    EnvironmentSampler sampler{equirectRGB, width, height};

    // 漫反射辐照度：余弦加权采样环境图。
    out.irradianceSize = irradianceSize;
    out.irradianceRGBA.assign(static_cast<size_t>(irradianceSize) * irradianceSize * 6 * 4, 0);
    constexpr uint32_t kIrradianceSamples = 128;
    for (uint32_t face = 0; face < 6; ++face) {
        for (uint32_t y = 0; y < irradianceSize; ++y) {
            for (uint32_t x = 0; x < irradianceSize; ++x) {
                const float u =
                    (static_cast<float>(x) + 0.5f) / static_cast<float>(irradianceSize) * 2.0f - 1.0f;
                const float v =
                    (static_cast<float>(y) + 0.5f) / static_cast<float>(irradianceSize) * 2.0f - 1.0f;
                const glm::vec3 normal = CubeDirection(face, u, v);

                glm::vec3 sum(0.0f);
                for (uint32_t i = 0; i < kIrradianceSamples; ++i) {
                    sum += sampler.Sample(
                        CosineSampleHemisphere(Hammersley(i, kIrradianceSamples), normal));
                }
                const glm::vec3 color = sum / static_cast<float>(kIrradianceSamples);
                const size_t offset =
                    ((static_cast<size_t>(face) * irradianceSize + y) * irradianceSize + x) * 4;
                WriteRGBA(out.irradianceRGBA, offset, color);
            }
        }
    }

    // 镜面预过滤：GGX 重要性采样环境图，逐 mip 递增粗糙度。
    out.prefilterSize = prefilterSize;
    uint32_t mipLevels = 1;
    for (uint32_t size = prefilterSize; size > 1; size >>= 1) {
        ++mipLevels;
    }
    out.prefilterMipLevels = mipLevels;
    out.prefilterMipsRGBA.resize(mipLevels);

    constexpr uint32_t kPrefilterSamples = 64;
    for (uint32_t mip = 0; mip < mipLevels; ++mip) {
        const uint32_t size = std::max(1u, prefilterSize >> mip);
        const float roughness =
            mipLevels > 1 ? static_cast<float>(mip) / static_cast<float>(mipLevels - 1) : 0.0f;
        std::vector<uint16_t>& mipData = out.prefilterMipsRGBA[mip];
        mipData.assign(static_cast<size_t>(size) * size * 6 * 4, 0);

        for (uint32_t face = 0; face < 6; ++face) {
            for (uint32_t y = 0; y < size; ++y) {
                for (uint32_t x = 0; x < size; ++x) {
                    const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(size) * 2.0f - 1.0f;
                    const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(size) * 2.0f - 1.0f;
                    const glm::vec3 normal = CubeDirection(face, u, v);
                    const glm::vec3 view = normal;

                    glm::vec3 sum(0.0f);
                    float weight = 0.0f;
                    for (uint32_t i = 0; i < kPrefilterSamples; ++i) {
                        const glm::vec3 halfway =
                            ImportanceSampleGGX(Hammersley(i, kPrefilterSamples), normal, roughness);
                        const glm::vec3 light =
                            glm::normalize(2.0f * glm::dot(view, halfway) * halfway - view);
                        const float NdotL = std::max(glm::dot(normal, light), 0.0f);
                        if (NdotL > 0.0f) {
                            sum += sampler.Sample(light) * NdotL;
                            weight += NdotL;
                        }
                    }
                    const glm::vec3 color = weight > 0.0f ? sum / weight : sampler.Sample(normal);
                    const size_t offset = ((static_cast<size_t>(face) * size + y) * size + x) * 4;
                    WriteRGBA(mipData, offset, color);
                }
            }
        }
    }
}

} // namespace vke
