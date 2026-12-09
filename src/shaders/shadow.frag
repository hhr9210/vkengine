#version 450
#extension GL_GOOGLE_include_directive : require

#include "common/material.glsl"

layout(location = 0) in vec2 fragUV;

// Bindless 材质：贴图数组 + 材质存储缓冲。
layout(set = 2, binding = 0) uniform sampler2D uTextures[1024];
layout(set = 2, binding = 1) readonly buffer MaterialBuffer {
    MaterialUniform materials[];
};
layout(push_constant) uniform PushConstants {
    ivec4 mode;
    uint materialIndex;
} pc;

// 与主着色器一致的抖动噪声：用固定图案随机丢弃透明片元，
// 阴影贴图经过 PCSS/PCF 多次采样后近似为半透明阴影。
float HashNoise(vec2 position) {
    return fract(sin(dot(position, vec2(12.9898, 78.233))) * 43758.5453);
}

void main() {
    MaterialUniform material = materials[pc.materialIndex];
    int alphaMode = int(material.materialExtra.x + 0.5);
    if (alphaMode == 0) {
        return;
    }

    // 阴影贴图从光源视角渲染，镂空面板往往接近掠射角，
    // 隐式求导会取到高 mip，把 0/1 的镂空 alpha 平均到阈值附近，
    // 导致阴影随机抖动。这里强制采样 mip0，保证镂空图案清晰。
    float alpha = textureLod(uTextures[pc.materialIndex * 3u], fragUV, 0.0).a *
                  material.baseColorFactor.a;
    if (alphaMode == 1) {
        // 镂空：低于阈值直接丢弃，投射透明阴影。
        if (alpha < material.materialExtra.y) {
            discard;
        }
        return;
    }

    // 混合材质：按 alpha 概率保留遮挡，得到部分透光的阴影。
    if (alpha < HashNoise(gl_FragCoord.xy)) {
        discard;
    }
}
