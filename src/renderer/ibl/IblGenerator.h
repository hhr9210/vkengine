#pragma once

#include <cstdint>
#include <vector>

namespace vke {

// CPU 生成的预过滤 IBL 数据（半精度浮点，RGBA/RG 顺序）。
struct IblData {
    uint32_t irradianceSize = 0;
    std::vector<uint16_t> irradianceRGBA; // 6 面，每面 irradianceSize^2

    uint32_t prefilterSize = 0;
    uint32_t prefilterMipLevels = 0;
    std::vector<std::vector<uint16_t>> prefilterMipsRGBA; // 每个 mip：6 面

    uint32_t brdfSize = 0;
    std::vector<uint16_t> brdfRG; // brdfSize^2
};

IblData GenerateIblData(uint32_t irradianceSize = 32, uint32_t prefilterSize = 128,
                        uint32_t brdfSize = 128);

// 由等距柱状 HDR 环境图生成辐照度与预过滤镜面立方体贴图。
// equirectRGB 为 width*height*3 的浮点数据，行优先，第 0 行对应天顶。
// 只填充 out 的 irradiance / prefilter 字段，BRDF LUT 仍由 GenerateIblData 提供。
void GenerateEnvironmentIbl(const float* equirectRGB, uint32_t width, uint32_t height, IblData& out,
                            uint32_t irradianceSize = 32, uint32_t prefilterSize = 128);

} // namespace vke
